#include "stream_parser.h"

#include "coder.h"
#include "telemetry/ids.h"

#include <cstring>

Protocol::StreamParser::StreamParser()
    : buffer_{},
      size_(0)
{
}

void Protocol::StreamParser::reset()
{
    size_ = 0;
}

bool Protocol::StreamParser::append(
    const uint8_t* data,
    size_t length,
    std::vector<Packet>& packets
)
{
    packets.clear();
    if (length > 0 && data == nullptr) {
        return false;
    }

    size_t consumed = 0;
    while (consumed < length) {
        if (!extractPackets(packets)) {
            return false;
        }

        const size_t freeSpace = sizeof(buffer_) - size_;
        if (freeSpace == 0) {
            return false;
        }

        const size_t remainingInput = length - consumed;
        const size_t copyLength = remainingInput < freeSpace
            ? remainingInput
            : freeSpace;

        memcpy(buffer_ + size_, data + consumed, copyLength);
        size_ += copyLength;
        consumed += copyLength;
    }

    return extractPackets(packets);
}

bool Protocol::StreamParser::extractPackets(std::vector<Packet>& packets)
{
    while (size_ >= HEADER_SIZE) {
        const uint16_t id = readLe16(buffer_);
        const uint16_t valueLength = readLe16(buffer_ + 2);

        // Не ждём тело заведомо запрещённого пакета и не позволяем LENGTH
        // удерживать парсер в ожидании десятков килобайт.
        if (!TelemetryIds::isKnown(id) ||
            !TelemetryIds::isValidLength(id,valueLength)) {
            return false;
        }

        const size_t packetLength =
            HEADER_SIZE + static_cast<size_t>(valueLength);
        if (size_ < packetLength) {
            return true;
        }

        Packet packet;
        if (!decodePacket(buffer_, packetLength, packet)) {
            return false;
        }
        packets.push_back(packet);

        const size_t remaining = size_ - packetLength;
        if (remaining > 0) {
            memmove(buffer_, buffer_ + packetLength, remaining);
        }
        size_ = remaining;
    }

    return true;
}
