#pragma once

#include "can/can_frame.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Diagnostics
{
namespace Elm
{
    constexpr std::uint8_t BUS = 0;
    constexpr std::uint32_t DEFAULT_REQUEST_ID = 0x7E0;
    constexpr std::uint32_t FUNCTIONAL_REQUEST_ID = 0x7DF;
    constexpr std::uint32_t DEFAULT_FILTER_ID = 0x7E8;
    constexpr std::size_t MAX_PAYLOAD = 96;

    bool buildSingleFrameRequest(
        const std::uint8_t* request,
        std::size_t length,
        std::uint32_t requestId,
        Can::Frame& frame);
    bool responseIdAccepted(
        std::uint32_t requestId,
        bool filterEnabled,
        bool filterExplicit,
        std::uint32_t filterId,
        std::uint32_t responseId);
    bool payloadMatches(
        const std::uint8_t* payload,
        std::size_t payloadLength,
        const std::uint8_t* request,
        std::size_t requestLength);

    class IsoTpAssembler
    {
    public:
        enum class Result : std::uint8_t
        {
            IGNORED,
            NEED_FLOW_CONTROL,
            COMPLETE,
            PROTOCOL_ERROR
        };

        Result consume(
            const Can::Frame& frame,
            const std::uint8_t* request,
            std::size_t requestLength);
        void reset();

        const std::uint8_t* payload() const;
        std::size_t payloadLength() const;
        std::uint32_t responseId() const;

    private:
        std::array<std::uint8_t,MAX_PAYLOAD> payload_{};
        std::size_t totalLength_ = 0;
        std::size_t currentLength_ = 0;
        std::uint32_t responseId_ = 0;
        std::uint8_t expectedSequence_ = 1;
        bool active_ = false;
    };
}
}
