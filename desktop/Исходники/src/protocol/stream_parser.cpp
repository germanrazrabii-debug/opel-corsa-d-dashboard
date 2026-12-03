#include "stream_parser.h"

#include "T_ID.h"
#include "coder.h"

#include <cstdint>
#include <utility>

namespace
{
constexpr qsizetype HEADER_SIZE = 4;
}

bool PACKET_STREAM::extract(
    QByteArray& buffer,
    std::vector<T_Packet>& packets,
    QString& error)
{
    packets.clear();
    error.clear();
    qsizetype offset = 0;

    while (buffer.size() - offset >= HEADER_SIZE)
    {
        const std::uint16_t id =
            static_cast<std::uint8_t>(buffer[offset]) |
            (static_cast<std::uint16_t>(
                 static_cast<std::uint8_t>(buffer[offset + 1])) << 8);
        const std::uint16_t length =
            static_cast<std::uint8_t>(buffer[offset + 2]) |
            (static_cast<std::uint16_t>(
                 static_cast<std::uint8_t>(buffer[offset + 3])) << 8);

        if (!ID::known(id) || !ID::value_size_valid(id,length))
        {
            error = QStringLiteral(
                "Неизвестный ID или неправильный LENGTH");
            return false;
        }

        const qsizetype packet_size =
            HEADER_SIZE + static_cast<qsizetype>(length);
        if (buffer.size() - offset < packet_size)break;

        const QByteArray packet_data = buffer.mid(offset,packet_size);
        std::vector<std::uint8_t> bytes;
        bytes.reserve(static_cast<std::size_t>(packet_size));
        for (char value : packet_data)
            bytes.push_back(static_cast<std::uint8_t>(value));

        T_Packet packet;
        if (!CODER::decoder(bytes,packet))
        {
            error = QStringLiteral("Получен повреждённый пакет");
            return false;
        }

        if (packet.id == TelemetryIds::FUEL_LEVEL_PERCENT &&
            (packet.value.size() != 1U || packet.value[0] > 100U))
        {
            error = QStringLiteral("Invalid FUEL_LEVEL_PERCENT value");
            return false;
        }

        packets.push_back(std::move(packet));
        offset += packet_size;
    }

    if (offset != 0)buffer.remove(0,offset);
    return true;
}
