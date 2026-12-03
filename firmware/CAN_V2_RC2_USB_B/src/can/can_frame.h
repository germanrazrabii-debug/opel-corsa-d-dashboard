#pragma once

#include <array>
#include <cstdint>

#include <can_protocol.h>

#include "swcan_config.h"

namespace Can
{
    struct Frame
    {
        std::uint8_t bus = 0;
        std::uint8_t flags = 0;
        std::uint8_t dlc = 0;
        std::uint32_t id = 0;
        std::uint64_t timestampUs = 0;
        std::uint32_t sequence = 0;
        std::array<std::uint8_t,CorsaCanProtocol::CAN_DATA_SIZE> data{};

        // Служебная копия чтения MCP2515 нужна для точной диагностики SPI.
        // В raw TCP-пакет эти поля не входят.
        std::uint8_t mcpReadStatus = 0;
        std::uint8_t mcpRxBuffer = 0xFF;
        std::uint8_t mcpRxControl = 0;
        std::array<std::uint8_t,13> mcpRaw{};
    };

    struct TxRequest
    {
        Frame frame;
        std::uint32_t requestId = 0;
        // Local transport metadata; it is intentionally not part of the
        // 20-byte CAN_TX_REQUEST wire value.
        std::uint32_t sessionGeneration = 0;
    };

    struct TxResult
    {
        std::uint8_t bus = 0;
        CorsaCanProtocol::TxStatus status =
            CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
        std::uint8_t txBuffer = CorsaCanProtocol::TxResult::NO_TX_BUFFER;
        std::uint32_t requestId = 0;
        std::uint32_t canId = 0;
        std::uint64_t timestampUs = 0;
    };

    struct BusLifecycle
    {
        std::uint8_t bus = 0;
        CorsaCanProtocol::BusLifecycleEvent event =
            CorsaCanProtocol::BusLifecycleEvent::STARTED;
        std::uint8_t stateFlags = 0;
        std::uint32_t sequence = 0;
        std::uint32_t reason = 0;
        std::uint64_t timestampUs = 0;
    };

    inline bool frameValid(const Frame& frame,bool receiveOnly = false)
    {
        const bool validBus=CorsaCanProtocol::active_bus_valid(frame.bus) ||
            (receiveOnly && Swcan::ENABLED && frame.bus==Swcan::BUS);
        if (!validBus ||
            !CorsaCanProtocol::dlc_valid(frame.dlc) ||
            !CorsaCanProtocol::can_id_valid(frame.id,frame.flags))
            return false;
        if ((frame.flags & CorsaCanProtocol::FLAG_RTR) != 0U)
            for (const std::uint8_t byte : frame.data)
                if (byte != 0U)return false;
        return true;
    }
}
