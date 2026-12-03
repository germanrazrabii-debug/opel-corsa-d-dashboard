#include "gvret_codec.h"

#include <can_protocol.h>

namespace
{
    void writeU32(std::uint8_t* output,std::uint32_t value)
    {
        output[0] = static_cast<std::uint8_t>(value);
        output[1] = static_cast<std::uint8_t>(value >> 8);
        output[2] = static_cast<std::uint8_t>(value >> 16);
        output[3] = static_cast<std::uint8_t>(value >> 24);
    }

    std::uint32_t readU32(const std::uint8_t* input)
    {
        return static_cast<std::uint32_t>(input[0]) |
               (static_cast<std::uint32_t>(input[1]) << 8) |
               (static_cast<std::uint32_t>(input[2]) << 16) |
               (static_cast<std::uint32_t>(input[3]) << 24);
    }
}

bool Diagnostics::Gvret::hostFramePayloadLength(
    const std::uint8_t* payload,
    std::size_t available,
    std::size_t& expectedLength)
{
    expectedLength = 0;
    if (payload == nullptr || available < 6)return false;
    const std::uint8_t bus = payload[4];
    const std::uint8_t dlc = payload[5];
    if (bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT ||
        !CorsaCanProtocol::dlc_valid(dlc))
        return false;
    expectedLength = 7U + dlc;
    return true;
}

bool Diagnostics::Gvret::decodeHostFrame(
    const std::uint8_t* payload,
    std::size_t length,
    Can::Frame& frame)
{
    std::size_t expectedLength = 0;
    if (!hostFramePayloadLength(
            payload,length,expectedLength) ||
        length != expectedLength)
        return false;

    const std::uint32_t rawId = readU32(payload);
    const bool extended = (rawId & 0x80000000UL) != 0U;
    const std::uint32_t id = rawId & 0x7FFFFFFFUL;
    const std::uint8_t flags =
        extended ? CorsaCanProtocol::FLAG_EXTENDED : 0U;
    if (!CorsaCanProtocol::can_id_valid(id,flags))return false;

    frame = Can::Frame();
    frame.bus = payload[4];
    frame.dlc = payload[5];
    frame.flags = flags;
    frame.id = id;
    for (std::size_t index = 0; index < frame.dlc; ++index)
        frame.data[index] = payload[index + 6];
    return true;
}

std::size_t Diagnostics::Gvret::encodeDeviceFrame(
    const Can::Frame& frame,
    std::uint32_t timestampUs,
    std::uint8_t* output,
    std::size_t capacity)
{
    if (output == nullptr ||
        frame.bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT ||
        !CorsaCanProtocol::flags_valid(frame.flags) ||
        (frame.flags & CorsaCanProtocol::FLAG_RTR) != 0U ||
        !CorsaCanProtocol::dlc_valid(frame.dlc) ||
        !CorsaCanProtocol::can_id_valid(frame.id,frame.flags))
        return 0;

    const std::size_t length = 12U + frame.dlc;
    if (capacity < length)return 0;
    output[0] = COMMAND_PREFIX;
    output[1] = SEND_FRAME;
    writeU32(output + 2,timestampUs);
    const std::uint32_t rawId = frame.id |
        (((frame.flags & CorsaCanProtocol::FLAG_EXTENDED) != 0U)
            ? 0x80000000UL : 0U);
    writeU32(output + 6,rawId);
    output[10] = static_cast<std::uint8_t>(
        (frame.bus << 4) | frame.dlc);
    for (std::size_t index = 0; index < frame.dlc; ++index)
        output[index + 11] = frame.data[index];
    // Original GVRET and SavvyCAN retain this byte but do not validate it.
    output[length - 1] = 0;
    return length;
}
