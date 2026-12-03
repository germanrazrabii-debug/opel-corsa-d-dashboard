#include "fuel_level_poller.h"

bool Diagnostics::FuelLevelPoller::deadlineReached(
    std::uint32_t nowMs,std::uint32_t deadlineMs)
{
    return static_cast<std::int32_t>(nowMs - deadlineMs) >= 0;
}

void Diagnostics::FuelLevelPoller::completeFailedAttempt(std::uint32_t nowMs)
{
    if (attempts_ >= MAX_ATTEMPTS)
    {
        // A real zero is accepted by acceptResponse().  This assignment is
        // only the documented ten-timeout fallback.
        fuelPercent_ = 0;
        attempts_ = 0;
        state_ = State::WAITING_TO_POLL;
        nextPollAtMs_ = nowMs + POLL_INTERVAL_MS;
        return;
    }

    // The next request is due immediately; the caller still returns to the
    // normal service loop, so no retry can overlap the prior one.
    state_ = State::WAITING_TO_POLL;
    nextPollAtMs_ = nowMs;
}

void Diagnostics::FuelLevelPoller::update(std::uint32_t nowMs)
{
    if (state_ == State::WAITING_FOR_TX &&
        deadlineReached(nowMs,deadlineMs_))
    {
        ++attempts_;
        completeFailedAttempt(nowMs);
        return;
    }

    if (state_ == State::WAITING_FOR_RESPONSE &&
        deadlineReached(nowMs,deadlineMs_))
    {
        completeFailedAttempt(nowMs);
    }
}

bool Diagnostics::FuelLevelPoller::requestDue(std::uint32_t nowMs) const
{
    return state_ == State::WAITING_TO_POLL &&
           deadlineReached(nowMs,nextPollAtMs_);
}

void Diagnostics::FuelLevelPoller::markRequestSubmitted(std::uint32_t nowMs)
{
    if (state_ != State::WAITING_TO_POLL)return;
    state_ = State::WAITING_FOR_TX;
    deadlineMs_ = nowMs + RESPONSE_TIMEOUT_MS;
}

void Diagnostics::FuelLevelPoller::markRequestNotSubmitted(
    std::uint32_t nowMs)
{
    if (state_ != State::WAITING_FOR_TX)return;
    state_ = State::WAITING_TO_POLL;
    nextPollAtMs_ = nowMs;
}

void Diagnostics::FuelLevelPoller::completeTransmit(
    CorsaCanProtocol::TxStatus status,std::uint32_t nowMs)
{
    if (state_ != State::WAITING_FOR_TX)return;

    ++attempts_;
    if (status != CorsaCanProtocol::TxStatus::SENT)
    {
        completeFailedAttempt(nowMs);
        return;
    }

    state_ = State::WAITING_FOR_RESPONSE;
    deadlineMs_ = nowMs + RESPONSE_TIMEOUT_MS;
}

bool Diagnostics::FuelLevelPoller::validResponse(const Can::Frame& frame)
{
    return frame.bus == 0U &&
           (frame.flags & (CorsaCanProtocol::FLAG_EXTENDED |
                           CorsaCanProtocol::FLAG_RTR)) == 0U &&
           frame.id >= 0x7E8U && frame.id <= 0x7EFU &&
           frame.dlc >= 4U && frame.dlc <= 8U &&
           frame.data[0] == 0x03U && frame.data[1] == 0x41U &&
           frame.data[2] == 0x2FU;
}

std::uint8_t Diagnostics::FuelLevelPoller::percentFromRaw(
    std::uint8_t rawValue)
{
    return static_cast<std::uint8_t>(
        (static_cast<std::uint32_t>(rawValue) * 100U + 127U) / 255U);
}

bool Diagnostics::FuelLevelPoller::acceptResponse(
    const Can::Frame& frame,std::uint32_t nowMs)
{
    if (state_ != State::WAITING_FOR_RESPONSE ||
        deadlineReached(nowMs,deadlineMs_) || !validResponse(frame))
        return false;

    fuelPercent_ = percentFromRaw(frame.data[3]);
    attempts_ = 0;
    state_ = State::WAITING_TO_POLL;
    nextPollAtMs_ = nowMs + POLL_INTERVAL_MS;
    return true;
}

std::uint8_t Diagnostics::FuelLevelPoller::fuelPercent() const
{
    return fuelPercent_;
}

std::uint8_t Diagnostics::FuelLevelPoller::attempts() const
{
    return attempts_;
}

bool Diagnostics::FuelLevelPoller::waitingForResponse() const
{
    return state_ == State::WAITING_FOR_RESPONSE;
}
