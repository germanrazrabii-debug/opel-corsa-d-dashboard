#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Protocol
{
    constexpr size_t HEADER_SIZE = 4;
    // Core -> ESP32 сейчас передаёт только атомарный TX-запрос (20 байт).
    // Небольшой жёсткий предел исключает старый постоянный буфер на 65 КБ.
    constexpr size_t MAX_VALUE_SIZE = 256;
    constexpr size_t MAX_PACKET_SIZE = HEADER_SIZE + MAX_VALUE_SIZE;

    struct Packet
    {
        uint16_t id = 0;
        std::vector<uint8_t> value;
    };
}
