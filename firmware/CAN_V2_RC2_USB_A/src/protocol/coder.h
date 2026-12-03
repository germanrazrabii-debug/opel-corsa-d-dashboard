#pragma once

#include "packet.h"

#include <Arduino.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Protocol
{
    bool createInt32Packet(uint16_t id, int32_t value, Packet& packet);
    bool createUint8Packet(uint16_t id, uint8_t value, Packet& packet);
    bool createUint32Packet(uint16_t id, uint32_t value, Packet& packet);
    bool createUint64Packet(uint16_t id, uint64_t value, Packet& packet);
    bool createDoublePacket(uint16_t id, double value, Packet& packet);
    bool createStringPacket(uint16_t id, const String& value, Packet& packet);
    bool createBinaryPacket(
        uint16_t id,const std::vector<uint8_t>& value,Packet& packet);

    bool encodePacket(const Packet& packet, std::vector<uint8_t>& output);
    bool decodePacket(const uint8_t* data, size_t length, Packet& packet);

    bool readInt32(const Packet& packet, int32_t& value);
    bool readUint8(const Packet& packet, uint8_t& value);
    bool readUint32(const Packet& packet, uint32_t& value);
    bool readUint64(const Packet& packet, uint64_t& value);
    bool readDouble(const Packet& packet, double& value);
    bool readString(const Packet& packet, String& value);

    uint16_t readLe16(const uint8_t* source);
}
