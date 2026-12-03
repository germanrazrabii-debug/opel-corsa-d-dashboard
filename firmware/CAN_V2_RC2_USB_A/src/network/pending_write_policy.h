#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace Network
{
namespace Detail
{
    constexpr std::uint32_t PENDING_WRITE_IDLE_TIMEOUT_MS = 20000;
    constexpr std::uint32_t PENDING_WRITE_ABSOLUTE_TIMEOUT_MS = 30000;
    // A nonblocking socket may briefly return EAGAIN while the peer drains
    // its receive window.  That is normal backpressure, not a transport
    // stall.  The acceptance contract already permits up to a one-second
    // receive gap, so only continuous lack of write progress for at least
    // that interval is reported as a TCP stall.
    constexpr std::uint32_t TCP_STALL_REPORT_THRESHOLD_MS = 1000;

    enum class PendingWriteExpiry
    {
        NONE,
        IDLE_TIMEOUT,
        ABSOLUTE_TIMEOUT
    };

    // Unsigned subtraction handles the millis() wrap only when the sampled
    // timestamp is actually in the past.  The supervisor runs on the other
    // core, so a heartbeat/progress value may advance just after it samples
    // nowMs.  In that case plain nowMs - timestamp underflows and looks like
    // an elapsed interval of almost 49 days.  Treat the upper half of the
    // modular range as a timestamp sampled just ahead of nowMs; all release
    // timeouts are many orders of magnitude below this boundary.
    inline bool elapsedAtLeast(
        std::uint32_t nowMs,
        std::uint32_t timestampMs,
        std::uint32_t intervalMs)
    {
        const std::uint32_t elapsed = nowMs - timestampMs;
        return elapsed < 0x80000000U && elapsed >= intervalMs;
    }

    inline PendingWriteExpiry pendingWriteExpiry(
        std::uint32_t nowMs,
        std::uint32_t startedAtMs,
        std::uint32_t lastProgressAtMs,
        std::uint32_t idleTimeoutMs,
        std::uint32_t absoluteTimeoutMs)
    {
        if (elapsedAtLeast(nowMs,startedAtMs,absoluteTimeoutMs))
            return PendingWriteExpiry::ABSOLUTE_TIMEOUT;
        if (elapsedAtLeast(nowMs,lastProgressAtMs,idleTimeoutMs))
            return PendingWriteExpiry::IDLE_TIMEOUT;
        return PendingWriteExpiry::NONE;
    }

    enum class SendAttemptClassification
    {
        PROGRESS,
        ZERO_PROGRESS,
        INTERRUPTED,
        RETRYABLE_RESOURCE_PRESSURE,
        FATAL
    };

    inline SendAttemptClassification classifySendAttempt(
        int sentBytes,
        int sendErrno)
    {
        if (sentBytes > 0)return SendAttemptClassification::PROGRESS;
        if (sentBytes == 0)
            return SendAttemptClassification::ZERO_PROGRESS;
        if (sendErrno == EINTR)
            return SendAttemptClassification::INTERRUPTED;
        if (sendErrno == EAGAIN || sendErrno == EWOULDBLOCK ||
            sendErrno == ENOBUFS || sendErrno == ENOMEM)
            return SendAttemptClassification::RETRYABLE_RESOURCE_PRESSURE;
        return SendAttemptClassification::FATAL;
    }

    inline std::size_t completePacketCount(
        const std::uint16_t* packetLengths,
        std::size_t packetCount,
        std::size_t writtenBytes)
    {
        if (packetLengths == nullptr)return 0;
        std::size_t complete = 0;
        std::size_t boundary = 0;
        while (complete < packetCount)
        {
            boundary += packetLengths[complete];
            if (boundary > writtenBytes)break;
            ++complete;
        }
        return complete;
    }

}
}
