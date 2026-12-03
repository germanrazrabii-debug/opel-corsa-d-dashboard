#pragma once

#include <cstddef>
#include <cstdint>

// Общая бинарная часть протокола ESP32 <-> Core.
// Здесь нет packed-структур: обе стороны читают и пишут поля по смещениям,
// поэтому выравнивание разных компиляторов не влияет на wire-формат.
namespace CorsaCanProtocol
{
    constexpr std::uint8_t FORMAT_VERSION = 1;

    constexpr std::uint8_t FLAG_EXTENDED = 0x01;
    constexpr std::uint8_t FLAG_RTR = 0x02;
    constexpr std::uint8_t ALLOWED_FLAGS = FLAG_EXTENDED | FLAG_RTR;

    constexpr std::uint32_t STANDARD_ID_MAX = 0x7FF;
    constexpr std::uint32_t EXTENDED_ID_MAX = 0x1FFFFFFF;
    constexpr std::uint8_t CAN_DATA_SIZE = 8;
    constexpr std::uint8_t ACTIVE_BUS_COUNT = 2;
    constexpr std::uint8_t MAX_BUS_COUNT = 3;

    namespace RawFrame
    {
        constexpr std::size_t VERSION_OFFSET = 0;
        constexpr std::size_t BUS_OFFSET = 1;
        constexpr std::size_t FLAGS_OFFSET = 2;
        constexpr std::size_t DLC_OFFSET = 3;
        constexpr std::size_t CAN_ID_OFFSET = 4;
        constexpr std::size_t TIMESTAMP_US_OFFSET = 8;
        constexpr std::size_t SEQUENCE_OFFSET = 16;
        constexpr std::size_t DATA_OFFSET = 20;
        constexpr std::size_t VALUE_SIZE = 28;
    }

    namespace TxRequest
    {
        constexpr std::size_t VERSION_OFFSET = 0;
        constexpr std::size_t BUS_OFFSET = 1;
        constexpr std::size_t FLAGS_OFFSET = 2;
        constexpr std::size_t DLC_OFFSET = 3;
        constexpr std::size_t CAN_ID_OFFSET = 4;
        constexpr std::size_t REQUEST_ID_OFFSET = 8;
        constexpr std::size_t DATA_OFFSET = 12;
        constexpr std::size_t VALUE_SIZE = 20;
    }

    namespace TxResult
    {
        constexpr std::size_t VERSION_OFFSET = 0;
        constexpr std::size_t BUS_OFFSET = 1;
        constexpr std::size_t STATUS_OFFSET = 2;
        constexpr std::size_t TX_BUFFER_OFFSET = 3;
        constexpr std::size_t REQUEST_ID_OFFSET = 4;
        constexpr std::size_t CAN_ID_OFFSET = 8;
        constexpr std::size_t TIMESTAMP_US_OFFSET = 12;
        constexpr std::size_t VALUE_SIZE = 20;
        constexpr std::uint8_t NO_TX_BUFFER = 0xFF;
    }

    namespace BusLifecycle
    {
        constexpr std::size_t VERSION_OFFSET = 0;
        constexpr std::size_t BUS_OFFSET = 1;
        constexpr std::size_t EVENT_OFFSET = 2;
        constexpr std::size_t STATE_FLAGS_OFFSET = 3;
        constexpr std::size_t SEQUENCE_OFFSET = 4;
        constexpr std::size_t REASON_OFFSET = 8;
        constexpr std::size_t TIMESTAMP_US_OFFSET = 12;
        constexpr std::size_t VALUE_SIZE = 20;

        constexpr std::uint8_t STATE_ENABLED = 0x01;
        constexpr std::uint8_t STATE_LISTEN_ONLY = 0x02;
        constexpr std::uint8_t STATE_HEALTHY = 0x04;
        constexpr std::uint8_t ALLOWED_STATE_FLAGS =
            STATE_ENABLED | STATE_LISTEN_ONLY | STATE_HEALTHY;
    }

    enum class TxStatus : std::uint8_t
    {
        SENT = 0,
        INVALID_BUS = 1,
        INVALID_CAN_ID = 2,
        INVALID_DLC = 3,
        CONTROLLER_DISABLED = 4,
        LISTEN_ONLY = 5,
        TX_QUEUE_FULL = 6,
        NO_FREE_TX_BUFFER = 7,
        ARBITRATION_LOST = 8,
        MCP_TX_ERROR = 9,
        TX_TIMEOUT = 10,
        INTERNAL_ERROR = 11,
        MCP_TX_ABORTED = 12,
        INVALID_REQUEST_ID = 13,
        REQUEST_ID_CONFLICT = 14,
        STALE_SESSION = 15
    };

    enum class BusLifecycleEvent : std::uint8_t
    {
        STARTED = 1,
        STOPPED = 2,
        RECOVERY_STARTED = 3,
        RECOVERED = 4,
        RECOVERY_FAILED = 5,
        RECONFIGURED = 6
    };

    inline constexpr bool flags_valid(std::uint8_t flags)
    {
        return (flags & static_cast<std::uint8_t>(~ALLOWED_FLAGS)) == 0;
    }

    inline constexpr bool bus_valid(std::uint8_t bus)
    {
        return bus < MAX_BUS_COUNT;
    }

    inline constexpr bool active_bus_valid(std::uint8_t bus)
    {
        return bus < ACTIVE_BUS_COUNT;
    }

    inline constexpr bool dlc_valid(std::uint8_t dlc)
    {
        return dlc <= CAN_DATA_SIZE;
    }

    inline constexpr bool can_id_valid(std::uint32_t can_id,std::uint8_t flags)
    {
        if (!flags_valid(flags))return false;

        const bool extended = (flags & FLAG_EXTENDED) != 0;
        return extended ? can_id <= EXTENDED_ID_MAX : can_id <= STANDARD_ID_MAX;
    }

    inline constexpr bool lifecycle_event_valid(BusLifecycleEvent event)
    {
        return event >= BusLifecycleEvent::STARTED &&
               event <= BusLifecycleEvent::RECONFIGURED;
    }

    inline constexpr bool lifecycle_state_flags_valid(std::uint8_t flags)
    {
        return (flags &
            static_cast<std::uint8_t>(~BusLifecycle::ALLOWED_STATE_FLAGS)) == 0;
    }
}
