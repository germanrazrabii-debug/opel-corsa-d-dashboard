#pragma once

#include "can/can_frame.h"

#include <cstddef>
#include <cstdint>

namespace Diagnostics
{
namespace Gvret
{
    constexpr std::uint8_t COMMAND_PREFIX = 0xF1;
    constexpr std::uint8_t SEND_FRAME = 0x00;
    constexpr std::uint8_t ECHO_FRAME = 0x0B;

    // Host-to-device frame payload (after F1/command):
    // id_le32, bus, dlc, data[dlc], legacy checksum.
    bool hostFramePayloadLength(
        const std::uint8_t* payload,
        std::size_t available,
        std::size_t& expectedLength);
    bool decodeHostFrame(
        const std::uint8_t* payload,
        std::size_t length,
        Can::Frame& frame);

    // Device-to-host frame:
    // F1, command, timestamp_le32, id_le32, bus_dlc, data[dlc],
    // legacy checksum. GVRET has no interoperable RTR bit, so RTR frames are
    // rejected instead of being silently presented as data frames.
    std::size_t encodeDeviceFrame(
        const Can::Frame& frame,
        std::uint32_t timestampUs,
        std::uint8_t* output,
        std::size_t capacity);
}
}
