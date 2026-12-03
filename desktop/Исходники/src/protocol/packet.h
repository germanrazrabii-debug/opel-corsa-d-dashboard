#pragma once

#include "T_ID.h"

#include <cstddef>
#include <cstdint>
#include <vector>
#include <QMetaType>

// Новый заголовок: [ID 2 байта][LENGTH 2 байта]. Всё little-endian.
inline constexpr std::size_t PACKET_HEADER_SIZE = 4;
inline constexpr std::size_t MAX_VALUE_SIZE = 65535;
inline constexpr std::size_t MAX_PACKET_SIZE = PACKET_HEADER_SIZE + MAX_VALUE_SIZE;

struct T_Packet
{
    std::uint16_t id = 0;
    std::vector<std::uint8_t> value;
};

Q_DECLARE_METATYPE(T_Packet)
