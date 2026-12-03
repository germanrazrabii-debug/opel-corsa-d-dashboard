#include "usb_protocol_v1.h"

#include <algorithm>
#include <cstring>

namespace
{
    std::uint16_t readU16(const std::uint8_t* data,std::size_t offset)
    {
        return static_cast<std::uint16_t>(data[offset]) |
            static_cast<std::uint16_t>(data[offset + 1U]) << 8U;
    }

    std::uint32_t readU32(const std::uint8_t* data,std::size_t offset)
    {
        return static_cast<std::uint32_t>(data[offset]) |
            static_cast<std::uint32_t>(data[offset + 1U]) << 8U |
            static_cast<std::uint32_t>(data[offset + 2U]) << 16U |
            static_cast<std::uint32_t>(data[offset + 3U]) << 24U;
    }

    std::uint64_t readU64(const std::uint8_t* data,std::size_t offset)
    {
        std::uint64_t result = 0U;
        for (std::size_t index = 0; index < 8U; ++index)
            result |= static_cast<std::uint64_t>(data[offset + index]) <<
                (8U * index);
        return result;
    }

    void writeU16(std::uint8_t* data,std::size_t offset,std::uint16_t value)
    {
        data[offset] = static_cast<std::uint8_t>(value);
        data[offset + 1U] = static_cast<std::uint8_t>(value >> 8U);
    }

    void writeU32(std::uint8_t* data,std::size_t offset,std::uint32_t value)
    {
        for (std::size_t index = 0; index < 4U; ++index)
            data[offset + index] = static_cast<std::uint8_t>(value >>
                (8U * index));
    }

    void writeU64(std::uint8_t* data,std::size_t offset,std::uint64_t value)
    {
        for (std::size_t index = 0; index < 8U; ++index)
            data[offset + index] = static_cast<std::uint8_t>(value >>
                (8U * index));
    }

    bool typeValid(Usb::FrameType type)
    {
        const auto value = static_cast<std::uint8_t>(type);
        return value >= static_cast<std::uint8_t>(Usb::FrameType::HELLO) &&
            value <= static_cast<std::uint8_t>(Usb::FrameType::ERROR);
    }

    bool payloadValid(const Usb::Packet& packet)
    {
        if (packet.payloadLength > Usb::MAX_PAYLOAD_SIZE)return false;
        if (packet.type == Usb::FrameType::CAN_RX)
            return packet.payloadLength == packet.dlc && packet.dlc <= 8U;
        if (packet.type == Usb::FrameType::CAN_TX_REQUEST)
            return packet.payloadLength >= Usb::TX_AUTHORIZATION_SIZE &&
                packet.payloadLength <= Usb::TX_AUTHORIZATION_SIZE + 8U;
        return true;
    }
}

std::uint32_t Usb::crc32(const std::uint8_t* data,std::size_t length)
{
    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t index = 0; index < length; ++index)
    {
        crc ^= data[index];
        for (std::uint8_t bit = 0U; bit < 8U; ++bit)
            crc = (crc >> 1U) ^
                ((crc & 1U) != 0U ? 0xEDB88320U : 0U);
    }
    return crc ^ 0xFFFFFFFFU;
}

bool Usb::encode(
    const Packet& packet,
    std::uint8_t* output,
    std::size_t capacity,
    std::size_t& outputLength)
{
    outputLength = 0U;
    if (output == nullptr || !typeValid(packet.type) ||
        !payloadValid(packet) || packet.bus > 0U ||
        (packet.type == FrameType::CAN_RX && packet.role != Role::CAN_HIGH) ||
        (packet.type == FrameType::CAN_TX_REQUEST && packet.role != Role::HOST))
        return false;

    const std::size_t total = HEADER_SIZE + packet.payloadLength + CRC_SIZE;
    if (total > capacity || total > MAX_RECORD_SIZE)return false;
    std::copy(MAGIC.begin(),MAGIC.end(),output);
    output[4U] = VERSION;
    output[5U] = static_cast<std::uint8_t>(packet.type);
    writeU16(output,6U,static_cast<std::uint16_t>(total));
    output[8U] = static_cast<std::uint8_t>(packet.role);
    output[9U] = packet.bus;
    output[10U] = packet.flags;
    output[11U] = packet.dlc;
    writeU32(output,12U,packet.sequence);
    writeU64(output,16U,packet.timestampUs);
    writeU32(output,24U,packet.canId);
    writeU32(output,28U,packet.correlationId);
    std::copy_n(packet.payload.begin(),packet.payloadLength,output + HEADER_SIZE);
    writeU32(output,total - CRC_SIZE,crc32(output,total - CRC_SIZE));
    outputLength = total;
    return true;
}

bool Usb::setTxAuthorization(
    Packet& request,const TxAuthorization& authorization)
{
    if (request.type != FrameType::CAN_TX_REQUEST ||
        request.role != Role::HOST || request.payloadLength != 0U)
        return false;
    writeU64(request.payload.data(),0U,authorization.bootId);
    writeU64(request.payload.data(),8U,authorization.capability);
    request.payloadLength = TX_AUTHORIZATION_SIZE;
    return true;
}

Usb::TxRequestValidation Usb::validateAuthorizedTxRequest(
    const Packet& request,
    const TxAuthorization& authorization,
    Can::TxRequest* decoded)
{
    if (request.type != FrameType::CAN_TX_REQUEST ||
        request.role != Role::HOST || request.bus != 0U ||
        request.correlationId == 0U || request.dlc > 8U ||
        request.payloadLength != TX_AUTHORIZATION_SIZE + request.dlc ||
        request.flags != 0U)
        return TxRequestValidation::INVALID_REQUEST;
    if (request.canId != 0x7DFU && request.canId != 0x7E0U)
        return TxRequestValidation::NOT_WHITELISTED;
    if (readU64(request.payload.data(),0U) != authorization.bootId ||
        readU64(request.payload.data(),8U) != authorization.capability)
        return TxRequestValidation::TOKEN_REJECTED;

    if (decoded != nullptr)
    {
        *decoded = Can::TxRequest();
        decoded->requestId = request.correlationId;
        decoded->sessionGeneration = static_cast<std::uint32_t>(
            authorization.bootId ^ (authorization.bootId >> 32U));
        decoded->frame.bus = request.bus;
        decoded->frame.flags = request.flags;
        decoded->frame.dlc = request.dlc;
        decoded->frame.id = request.canId;
        decoded->frame.sequence = request.sequence;
        for (std::size_t index = 0; index < request.dlc; ++index)
            decoded->frame.data[index] =
                request.payload[TX_AUTHORIZATION_SIZE + index];
    }
    return TxRequestValidation::ACCEPTED;
}

bool Usb::decodeAuthorizedTxRequest(
    const Packet& request,
    const TxAuthorization& authorization,
    Can::TxRequest& decoded)
{
    return validateAuthorizedTxRequest(request,authorization,&decoded) ==
        TxRequestValidation::ACCEPTED;
}

void Usb::StreamParser::reset()
{
    statistics_.partialBytes += static_cast<std::uint32_t>(size_);
    size_ = 0U;
}

void Usb::StreamParser::discardPrefix(std::size_t count,bool accountNoise)
{
    count = std::min(count,size_);
    if (count == 0U)return;
    const std::size_t remaining = size_ - count;
    std::memmove(buffer_.data(),buffer_.data() + count,remaining);
    size_ = remaining;
    if (accountNoise)statistics_.noiseBytes += static_cast<std::uint32_t>(count);
}

bool Usb::StreamParser::tryDecode(Packet& packet)
{
    if (size_ < 4U)return false;
    std::size_t marker = 0U;
    while (marker + 4U <= size_ &&
           !std::equal(MAGIC.begin(),MAGIC.end(),buffer_.begin() + marker))
        ++marker;
    if (marker != 0U)
    {
        if (marker + 4U > size_)
        {
            const std::size_t keep = std::min<std::size_t>(3U,size_);
            discardPrefix(size_ - keep);
            return false;
        }
        discardPrefix(marker);
        if (size_ < 4U)return false;
    }
    if (size_ < HEADER_SIZE)return false;
    const std::uint16_t total = readU16(buffer_.data(),6U);
    const auto type = static_cast<FrameType>(buffer_[5U]);
    if (buffer_[4U] != VERSION || !typeValid(type) ||
        total < HEADER_SIZE + CRC_SIZE || total > MAX_RECORD_SIZE)
    {
        ++statistics_.framingErrors;
        discardPrefix(1U);
        return false;
    }
    if (size_ < total)return false;
    const std::uint32_t expected = readU32(buffer_.data(),total - CRC_SIZE);
    const std::uint32_t actual = crc32(buffer_.data(),total - CRC_SIZE);
    if (expected != actual)
    {
        ++statistics_.crcErrors;
        discardPrefix(1U);
        return false;
    }

    packet = Packet();
    packet.type = type;
    packet.role = static_cast<Role>(buffer_[8U]);
    packet.bus = buffer_[9U];
    packet.flags = buffer_[10U];
    packet.dlc = buffer_[11U];
    packet.sequence = readU32(buffer_.data(),12U);
    packet.timestampUs = readU64(buffer_.data(),16U);
    packet.canId = readU32(buffer_.data(),24U);
    packet.correlationId = readU32(buffer_.data(),28U);
    packet.payloadLength = static_cast<std::uint8_t>(total - HEADER_SIZE - CRC_SIZE);
    std::copy_n(buffer_.begin() + HEADER_SIZE,packet.payloadLength,packet.payload.begin());
    if (!payloadValid(packet))
    {
        ++statistics_.framingErrors;
        discardPrefix(1U);
        return false;
    }
    discardPrefix(total,false);
    ++statistics_.validFrames;
    return true;
}

bool Usb::StreamParser::feed(std::uint8_t byte,Packet& packet)
{
    ++statistics_.inputBytes;
    if (size_ == buffer_.size())
    {
        ++statistics_.framingErrors;
        discardPrefix(1U);
    }
    buffer_[size_++] = byte;
    return tryDecode(packet);
}
