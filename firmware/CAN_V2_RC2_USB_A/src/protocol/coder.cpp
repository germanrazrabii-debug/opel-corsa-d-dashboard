#include "coder.h"

#include "telemetry/ids.h"

#include <cstring>

namespace
{
    void writeLe16(uint8_t* destination, uint16_t value)
    {
        destination[0] = static_cast<uint8_t>(value & 0xFFU);
        destination[1] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    }

    void writeLe32(uint8_t* destination, uint32_t value)
    {
        for (uint8_t index = 0; index < 4; ++index) {
            destination[index] = static_cast<uint8_t>(
                (value >> (index * 8U)) & 0xFFU
            );
        }
    }

    void writeLe64(uint8_t* destination, uint64_t value)
    {
        for (uint8_t index = 0; index < 8; ++index) {
            destination[index] = static_cast<uint8_t>(
                (value >> (index * 8U)) & 0xFFU
            );
        }
    }

    uint32_t readLe32(const uint8_t* source)
    {
        uint32_t value = 0;
        for (uint8_t index = 0; index < 4; ++index) {
            value |= static_cast<uint32_t>(source[index]) << (index * 8U);
        }
        return value;
    }

    uint64_t readLe64(const uint8_t* source)
    {
        uint64_t value = 0;
        for (uint8_t index = 0; index < 8; ++index) {
            value |= static_cast<uint64_t>(source[index]) << (index * 8U);
        }
        return value;
    }

    bool assignValue(
        uint16_t id,
        const uint8_t* data,
        size_t length,
        Protocol::Packet& packet
    )
    {
        if (length > Protocol::MAX_VALUE_SIZE ||
            !TelemetryIds::isValidLength(id,length) ||
            (length > 0 && data == nullptr)) {
            return false;
        }

        packet.id = id;
        packet.value.clear();
        if (length > 0) {
            packet.value.assign(data, data + length);
        }
        return true;
    }
}

uint16_t Protocol::readLe16(const uint8_t* source)
{
    return static_cast<uint16_t>(source[0]) |
           (static_cast<uint16_t>(source[1]) << 8U);
}

bool Protocol::createInt32Packet(uint16_t id, int32_t value, Packet& packet)
{
    if (!TelemetryIds::isInt32(id)) {
        return false;
    }

    uint8_t encoded[4] = {};
    writeLe32(encoded, static_cast<uint32_t>(value));
    return assignValue(id, encoded, sizeof(encoded), packet);
}

bool Protocol::createUint8Packet(uint16_t id,uint8_t value,Packet& packet)
{
    if (!TelemetryIds::isUint8(id))return false;
    if (id == TelemetryIds::FUEL_LEVEL_PERCENT && value > 100U)
        return false;
    return assignValue(id,&value,1,packet);
}

bool Protocol::createUint32Packet(uint16_t id,uint32_t value,Packet& packet)
{
    if (!TelemetryIds::isUint32(id))return false;
    uint8_t encoded[4] = {};
    writeLe32(encoded,value);
    return assignValue(id,encoded,sizeof(encoded),packet);
}

bool Protocol::createUint64Packet(uint16_t id,uint64_t value,Packet& packet)
{
    if (!TelemetryIds::isUint64(id))return false;
    uint8_t encoded[8] = {};
    writeLe64(encoded,value);
    return assignValue(id,encoded,sizeof(encoded),packet);
}

bool Protocol::createDoublePacket(uint16_t id, double value, Packet& packet)
{
    static_assert(sizeof(double) == 8, "double must use IEEE-754 binary64");
    if (!TelemetryIds::isDouble(id)) {
        return false;
    }

    uint64_t bits = 0;
    uint8_t encoded[8] = {};
    memcpy(&bits, &value, sizeof(bits));
    writeLe64(encoded, bits);
    return assignValue(id, encoded, sizeof(encoded), packet);
}

bool Protocol::createStringPacket(
    uint16_t id,
    const String& value,
    Packet& packet
)
{
    if (!TelemetryIds::isString(id)) {
        return false;
    }

    const size_t length = value.length();
    const uint8_t* data = reinterpret_cast<const uint8_t*>(value.c_str());
    return assignValue(id, data, length, packet);
}

bool Protocol::createBinaryPacket(
    uint16_t id,
    const std::vector<uint8_t>& value,
    Packet& packet)
{
    if (!TelemetryIds::isBinary(id))return false;
    return assignValue(id,value.data(),value.size(),packet);
}

bool Protocol::encodePacket(const Packet& packet, std::vector<uint8_t>& output)
{
    const size_t valueLength = packet.value.size();
    if (!TelemetryIds::isValidLength(packet.id, valueLength)) {
        return false;
    }

    output.resize(HEADER_SIZE + valueLength);
    writeLe16(output.data(), packet.id);
    writeLe16(output.data() + 2, static_cast<uint16_t>(valueLength));

    if (valueLength > 0) {
        memcpy(output.data() + HEADER_SIZE, packet.value.data(), valueLength);
    }
    return true;
}

bool Protocol::decodePacket(
    const uint8_t* data,
    size_t length,
    Packet& packet
)
{
    if (data == nullptr || length < HEADER_SIZE) {
        return false;
    }

    const uint16_t id = readLe16(data);
    const uint16_t valueLength = readLe16(data + 2);

    if (length != HEADER_SIZE + static_cast<size_t>(valueLength)) {
        return false;
    }

    return assignValue(id, data + HEADER_SIZE, valueLength, packet);
}

bool Protocol::readInt32(const Packet& packet, int32_t& value)
{
    if (packet.value.size() != 4) {
        return false;
    }

    value = static_cast<int32_t>(readLe32(packet.value.data()));
    return true;
}

bool Protocol::readUint8(const Packet& packet,uint8_t& value)
{
    if (packet.value.size() != 1)return false;
    value = packet.value[0];
    return true;
}

bool Protocol::readUint32(const Packet& packet,uint32_t& value)
{
    if (packet.value.size() != 4)return false;
    value = readLe32(packet.value.data());
    return true;
}

bool Protocol::readUint64(const Packet& packet,uint64_t& value)
{
    if (packet.value.size() != 8)return false;
    value = readLe64(packet.value.data());
    return true;
}

bool Protocol::readDouble(const Packet& packet, double& value)
{
    if (packet.value.size() != 8) {
        return false;
    }

    const uint64_t bits = readLe64(packet.value.data());
    memcpy(&value, &bits, sizeof(value));
    return true;
}

bool Protocol::readString(const Packet& packet, String& value)
{
    if (packet.value.size() > MAX_VALUE_SIZE) {
        return false;
    }

    value = String();
    value.reserve(packet.value.size());
    for (size_t index = 0; index < packet.value.size(); ++index) {
        value += static_cast<char>(packet.value[index]);
    }
    return true;
}
