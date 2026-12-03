#include "production_writer.h"

#include <algorithm>

Network::Detail::ProductionWriter::ProductionWriter(
    std::uint32_t retryIntervalMs,
    std::uint32_t idleTimeoutMs,
    std::uint32_t absoluteTimeoutMs)
    : retryIntervalMs_(retryIntervalMs),
      idleTimeoutMs_(idleTimeoutMs),
      absoluteTimeoutMs_(absoluteTimeoutMs)
{
}

bool Network::Detail::ProductionWriter::begin(
    std::size_t length,
    int socketFd,
    std::uint32_t generation,
    std::uint32_t nowMs)
{
    reset();
    if (length == 0 || socketFd < 0 || generation == 0)return false;
    active_ = true;
    length_ = length;
    socketFd_ = socketFd;
    generation_ = generation;
    startedAtMs_ = nowMs;
    lastProgressAtMs_ = nowMs;
    nextAttemptAtMs_ = nowMs;
    return true;
}

Network::Detail::WriterDecision
Network::Detail::ProductionWriter::prepare(
    std::uint32_t nowMs,
    int socketFd,
    std::uint32_t generation,
    bool connected) const
{
    if (!active_)return decision(WriterAction::WAIT);
    if (!connected || socketFd < 0 || socketFd != socketFd_)
        return decision(
            WriterAction::CLOSE,WriterCloseReason::SOCKET_CHANGED);
    if (generation == 0 || generation != generation_)
        return decision(
            WriterAction::CLOSE,WriterCloseReason::SESSION_CHANGED);

    const PendingWriteExpiry expiry = pendingWriteExpiry(
        nowMs,startedAtMs_,lastProgressAtMs_,
        idleTimeoutMs_,absoluteTimeoutMs_);
    if (expiry == PendingWriteExpiry::IDLE_TIMEOUT)
        return decision(
            WriterAction::CLOSE,WriterCloseReason::IDLE_TIMEOUT);
    if (expiry == PendingWriteExpiry::ABSOLUTE_TIMEOUT)
        return decision(
            WriterAction::CLOSE,WriterCloseReason::ABSOLUTE_TIMEOUT);

    if (static_cast<std::int32_t>(nowMs - nextAttemptAtMs_) < 0)
        return decision(WriterAction::WAIT);
    return decision(WriterAction::ATTEMPT);
}

Network::Detail::WriterDecision
Network::Detail::ProductionWriter::recordSendResult(
    int sentBytes,
    int sendErrno,
    std::uint32_t nowMs)
{
    if (!active_)return decision(WriterAction::WAIT);

    const SendAttemptClassification classification =
        classifySendAttempt(sentBytes,sendErrno);
    if (classification == SendAttemptClassification::PROGRESS)
    {
        const std::size_t progress = std::min(
            static_cast<std::size_t>(sentBytes),length_ - offset_);
        offset_ += progress;
        lastProgressAtMs_ = nowMs;
        nextAttemptAtMs_ = nowMs;
        WriterDecision result = decision(
            offset_ == length_ ? WriterAction::COMPLETE :
                                 WriterAction::PROGRESS);
        result.classification = classification;
        return result;
    }

    if (classification == SendAttemptClassification::ZERO_PROGRESS ||
        classification == SendAttemptClassification::INTERRUPTED ||
        classification ==
            SendAttemptClassification::RETRYABLE_RESOURCE_PRESSURE)
    {
        nextAttemptAtMs_ = nowMs + retryIntervalMs_;
        WriterDecision result = decision(WriterAction::RETRY);
        result.classification = classification;
        return result;
    }

    WriterDecision result = decision(
        WriterAction::CLOSE,WriterCloseReason::FATAL_SEND_ERROR);
    result.classification = classification;
    return result;
}

Network::Detail::WriterDecision
Network::Detail::ProductionWriter::discardUnwritten(std::size_t bytes)
{
    if (!active_ || bytes > length_ - offset_)
        return decision(WriterAction::CLOSE,
                        WriterCloseReason::FATAL_SEND_ERROR);
    offset_ += bytes;
    return decision(
        offset_ == length_ ? WriterAction::COMPLETE : WriterAction::PROGRESS);
}

void Network::Detail::ProductionWriter::reset()
{
    active_ = false;
    length_ = 0;
    offset_ = 0;
    socketFd_ = -1;
    generation_ = 0;
    startedAtMs_ = 0;
    lastProgressAtMs_ = 0;
    nextAttemptAtMs_ = 0;
}

bool Network::Detail::ProductionWriter::active() const
{
    return active_;
}

std::size_t Network::Detail::ProductionWriter::length() const
{
    return length_;
}

std::size_t Network::Detail::ProductionWriter::offset() const
{
    return offset_;
}

std::uint32_t Network::Detail::ProductionWriter::startedAtMs() const
{
    return startedAtMs_;
}

std::uint32_t Network::Detail::ProductionWriter::lastProgressAtMs() const
{
    return lastProgressAtMs_;
}

std::uint32_t Network::Detail::ProductionWriter::nextAttemptAtMs() const
{
    return nextAttemptAtMs_;
}

int Network::Detail::ProductionWriter::socketFd() const
{
    return socketFd_;
}

std::uint32_t Network::Detail::ProductionWriter::generation() const
{
    return generation_;
}

Network::Detail::WriterDecision
Network::Detail::ProductionWriter::decision(
    WriterAction action,
    WriterCloseReason closeReason) const
{
    WriterDecision result;
    result.action = action;
    result.closeReason = closeReason;
    result.offset = offset_;
    result.remaining = length_ - offset_;
    return result;
}
