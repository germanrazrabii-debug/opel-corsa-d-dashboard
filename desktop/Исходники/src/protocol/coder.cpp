#include "coder.h"
#include "../GLOBAL.h"

#include <bit>
#include <cstddef>
#include <limits>
#include <utility>

namespace
{
template<typename T>
std::vector<std::uint8_t> number_to_bytes(T value)
{
    // Разбираем число на отдельные байты little-endian
    std::vector<std::uint8_t> bytes(sizeof(T));

    for (std::size_t i = 0; i < sizeof(T); ++i)
    {
        bytes[i] = static_cast<std::uint8_t>(
            (value >> (i * 8)) & static_cast<T>(0xFF));
    }

    return bytes;
}

template<typename T>
bool bytes_to_number(const std::vector<std::uint8_t>& bytes,T& value)
{
    // Собираем обычное число обратно из little-endian байтов
    if (bytes.size() != sizeof(T))return false;

    T result = 0;

    for (std::size_t i = 0; i < sizeof(T); ++i)
    {
        result |= static_cast<T>(bytes[i]) << (i * 8);
    }

    value = result;
    return true;
}

T_Packet build_packet(
    std::uint16_t id,
    std::vector<std::uint8_t> value)
{
    T_Packet packet;

    if (!ID::known(id))
    {
        qWarning() << "[create_packet] Неизвестный ID:" << id;
        return packet;
    }

    if (!ID::value_size_valid(id,value.size()))
    {
        qWarning() << "[create_packet] Неправильный размер VALUE для ID:"
                   << id << value.size();
        return packet;
    }

    packet.id = id;
    packet.value = std::move(value);
    return packet;
}
}

bool CODER::encoder(const T_Packet& packet,std::vector<std::uint8_t>& bytes)
{
    CORSA_DEBUG_LOG << "[encoder] Сборка пакета: Запущена";

    if (packet.id == 0 || !ID::known(packet.id))
    {
        qWarning() << "[encoder] Неизвестный или пустой ID:" << packet.id;
        return false;
    }

    if (packet.value.size() > std::numeric_limits<std::uint16_t>::max() ||
        !ID::value_size_valid(packet.id,packet.value.size()))
    {
        qWarning() << "[encoder] Неправильный размер VALUE для ID:"
                   << packet.id << packet.value.size();
        return false;
    }

    bytes.clear();
    bytes.reserve(PACKET_HEADER_SIZE + packet.value.size());

    const std::uint16_t length =
        static_cast<std::uint16_t>(packet.value.size());

    // Собираем [ID][LENGTH][VALUE], все многобайтовые числа little-endian
    bytes.push_back(static_cast<std::uint8_t>(packet.id & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((packet.id >> 8) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>(length & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
    bytes.insert(bytes.end(),packet.value.begin(),packet.value.end());

    CORSA_DEBUG_LOG << "[encoder] Сборка пакета: Завершена";
    return true;
}

bool CODER::decoder(const std::vector<std::uint8_t>& bytes,T_Packet& packet)
{
    if (bytes.size() < PACKET_HEADER_SIZE)
    {
        qWarning() << "[decoder] Заголовок меньше четырёх байт";
        return false;
    }

    const std::uint16_t id =
        static_cast<std::uint16_t>(bytes[0]) |
        (static_cast<std::uint16_t>(bytes[1]) << 8);

    const std::uint16_t length =
        static_cast<std::uint16_t>(bytes[2]) |
        (static_cast<std::uint16_t>(bytes[3]) << 8);

    if (id == 0 || !ID::known(id))
    {
        qWarning() << "[decoder] Получен пустой или неизвестный ID:" << id;
        return false;
    }

    if (bytes.size() != PACKET_HEADER_SIZE + length)
    {
        qWarning() << "[decoder] LENGTH не совпал с реальным размером пакета";
        return false;
    }

    if (!ID::value_size_valid(id,length))
    {
        qWarning() << "[decoder] Неправильный размер VALUE для ID:"
                   << id << length;
        return false;
    }

    T_Packet decoded;
    decoded.id = id;
    decoded.value.assign(
        bytes.begin() + static_cast<std::ptrdiff_t>(PACKET_HEADER_SIZE),
        bytes.end());

    packet = std::move(decoded);

    CORSA_DEBUG_LOG << "[decoder] Пакет разобран, ID:" << id;
    return true;
}

// Кладём готовое значение в VALUE
T_Packet CODER::create_packet(std::uint16_t id,std::uint8_t value)
{
    return build_packet(id,number_to_bytes(value));
}

T_Packet CODER::create_packet(std::uint16_t id,std::int32_t value)
{
    const std::uint32_t raw = static_cast<std::uint32_t>(value);
    return build_packet(id,number_to_bytes(raw));
}

T_Packet CODER::create_packet(std::uint16_t id,std::uint32_t value)
{
    return build_packet(id,number_to_bytes(value));
}

T_Packet CODER::create_packet(std::uint16_t id,std::uint64_t value)
{
    return build_packet(id,number_to_bytes(value));
}

T_Packet CODER::create_packet(std::uint16_t id,float value)
{
    static_assert(sizeof(float) == 4);
    const std::uint32_t raw = std::bit_cast<std::uint32_t>(value);
    return build_packet(id,number_to_bytes(raw));
}

T_Packet CODER::create_packet(std::uint16_t id,double value)
{
    static_assert(sizeof(double) == 8);
    const std::uint64_t raw = std::bit_cast<std::uint64_t>(value);
    return build_packet(id,number_to_bytes(raw));
}

T_Packet CODER::create_packet(std::uint16_t id,const std::string& value)
{
    std::vector<std::uint8_t> bytes(value.begin(),value.end());
    return build_packet(id,std::move(bytes));
}

T_Packet CODER::create_packet(
    std::uint16_t id,
    const std::vector<std::uint8_t>& value)
{
    return build_packet(id,value);
}

// Обратная операция: берём VALUE и собираем из его байтов нужное значение
bool CODER::read_value(const T_Packet& packet,std::uint8_t& value)
{
    return bytes_to_number(packet.value,value);
}

bool CODER::read_value(const T_Packet& packet,std::int32_t& value)
{
    std::uint32_t raw = 0;
    if (!bytes_to_number(packet.value,raw))return false;

    value = std::bit_cast<std::int32_t>(raw);
    return true;
}

bool CODER::read_value(const T_Packet& packet,std::uint32_t& value)
{
    return bytes_to_number(packet.value,value);
}

bool CODER::read_value(const T_Packet& packet,std::uint64_t& value)
{
    return bytes_to_number(packet.value,value);
}

bool CODER::read_value(const T_Packet& packet,float& value)
{
    std::uint32_t raw = 0;
    if (!bytes_to_number(packet.value,raw))return false;

    value = std::bit_cast<float>(raw);
    return true;
}

bool CODER::read_value(const T_Packet& packet,double& value)
{
    std::uint64_t raw = 0;
    if (!bytes_to_number(packet.value,raw))return false;

    value = std::bit_cast<double>(raw);
    return true;
}

bool CODER::read_value(const T_Packet& packet,std::string& value)
{
    value.assign(packet.value.begin(),packet.value.end());
    return true;
}
