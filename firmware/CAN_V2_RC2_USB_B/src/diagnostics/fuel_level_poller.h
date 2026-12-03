#pragma once

#include "can/can_frame.h"

#include <cstdint>

namespace Diagnostics
{
    // Non-blocking OBD-II service 01/PID 2F state machine.  It contains no
    // Arduino or MCP2515 calls so its timing and response filtering stay
    // deterministic and are covered by the native focused test.
    class FuelLevelPoller
    {
    public:
        static constexpr std::uint32_t POLL_INTERVAL_MS = 60000U;
        static constexpr std::uint32_t RESPONSE_TIMEOUT_MS = 400U;
        static constexpr std::uint8_t MAX_ATTEMPTS = 10U;

        void update(std::uint32_t nowMs);
        bool requestDue(std::uint32_t nowMs) const;
        void markRequestSubmitted(std::uint32_t nowMs);
        void markRequestNotSubmitted(std::uint32_t nowMs);
        void completeTransmit(
            CorsaCanProtocol::TxStatus status,std::uint32_t nowMs);
        bool acceptResponse(const Can::Frame& frame,std::uint32_t nowMs);

        std::uint8_t fuelPercent() const;
        std::uint8_t attempts() const;
        bool waitingForResponse() const;

        static bool validResponse(const Can::Frame& frame);
        static std::uint8_t percentFromRaw(std::uint8_t rawValue);

    private:
        enum class State : std::uint8_t
        {
            WAITING_TO_POLL,
            WAITING_FOR_TX,
            WAITING_FOR_RESPONSE
        };

        static bool deadlineReached(
            std::uint32_t nowMs,std::uint32_t deadlineMs);
        void completeFailedAttempt(std::uint32_t nowMs);

        State state_ = State::WAITING_TO_POLL;
        std::uint32_t nextPollAtMs_ = 0;
        std::uint32_t deadlineMs_ = 0;
        std::uint8_t attempts_ = 0;
        std::uint8_t fuelPercent_ = 0;
    };
}
