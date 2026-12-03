#include "elm_obd_codec.h"

#include <can_protocol.h>

namespace
{
    constexpr std::uint32_t EXTRA_RESPONSE_IDS[] = {0x643,0x644};
}

bool Diagnostics::Elm::buildSingleFrameRequest(
    const std::uint8_t* request,
    std::size_t length,
    std::uint32_t requestId,
    Can::Frame& frame)
{
    if (request == nullptr || length == 0 || length > 7 ||
        requestId > CorsaCanProtocol::STANDARD_ID_MAX)
        return false;
    frame = Can::Frame();
    frame.bus = BUS;
    frame.id = requestId;
    frame.dlc = 8;
    frame.data[0] = static_cast<std::uint8_t>(length);
    for (std::size_t index = 0; index < length; ++index)
        frame.data[index + 1] = request[index];
    return true;
}

bool Diagnostics::Elm::responseIdAccepted(
    std::uint32_t requestId,
    bool filterEnabled,
    bool filterExplicit,
    std::uint32_t filterId,
    std::uint32_t responseId)
{
    const bool standardRequest =
        requestId == DEFAULT_REQUEST_ID ||
        requestId == FUNCTIONAL_REQUEST_ID;
    if (filterEnabled)
    {
        if (responseId == filterId)return true;
        if (!filterExplicit && standardRequest)
            for (const std::uint32_t id : EXTRA_RESPONSE_IDS)
                if (responseId == id)return true;
        return false;
    }
    if (requestId <= 0x7E7 && responseId == requestId + 8)return true;
    if (standardRequest && responseId >= 0x7E8 && responseId <= 0x7EF)
        return true;
    if (standardRequest)
        for (const std::uint32_t id : EXTRA_RESPONSE_IDS)
            if (responseId == id)return true;
    return false;
}

bool Diagnostics::Elm::payloadMatches(
    const std::uint8_t* payload,
    std::size_t payloadLength,
    const std::uint8_t* request,
    std::size_t requestLength)
{
    if (payload == nullptr || request == nullptr ||
        payloadLength == 0 || requestLength == 0)
        return false;
    if (payloadLength >= 2 &&
        payload[0] == 0x7F &&
        payload[1] == request[0])
        return true;
    if (payload[0] != static_cast<std::uint8_t>(request[0] + 0x40))
        return false;
    const std::size_t compare =
        requestLength > 3 ? 2 : requestLength - 1;
    if (payloadLength < compare + 1)return false;
    for (std::size_t index = 0; index < compare; ++index)
        if (payload[index + 1] != request[index + 1])return false;
    return true;
}

Diagnostics::Elm::IsoTpAssembler::Result
Diagnostics::Elm::IsoTpAssembler::consume(
    const Can::Frame& frame,
    const std::uint8_t* request,
    std::size_t requestLength)
{
    if (frame.bus != BUS ||
        (frame.flags & (CorsaCanProtocol::FLAG_EXTENDED |
                        CorsaCanProtocol::FLAG_RTR)) != 0U ||
        frame.dlc == 0 || frame.dlc > 8)
        return Result::IGNORED;

    const std::uint8_t type = frame.data[0] & 0xF0U;
    if (type == 0x00)
    {
        const std::size_t length = frame.data[0] & 0x0FU;
        if (length > 7 || length + 1U > frame.dlc)
            return Result::PROTOCOL_ERROR;
        if (!Elm::payloadMatches(
                frame.data.data() + 1,length,request,requestLength))
            return Result::IGNORED;
        reset();
        responseId_ = frame.id;
        currentLength_ = length;
        totalLength_ = length;
        for (std::size_t index = 0; index < length; ++index)
            payload_[index] = frame.data[index + 1];
        return Result::COMPLETE;
    }

    if (type == 0x10)
    {
        if (frame.dlc < 2)
            return Result::PROTOCOL_ERROR;
        const std::size_t total =
            (static_cast<std::size_t>(frame.data[0] & 0x0FU) << 8) |
            frame.data[1];
        if (total <= 7 || total > MAX_PAYLOAD)
        {
            reset();
            return Result::PROTOCOL_ERROR;
        }
        reset();
        active_ = true;
        responseId_ = frame.id;
        totalLength_ = total;
        for (std::size_t index = 2;
             index < frame.dlc && currentLength_ < totalLength_;
             ++index)
            payload_[currentLength_++] = frame.data[index];
        return Result::NEED_FLOW_CONTROL;
    }

    if (type == 0x20)
    {
        if (!active_ || frame.id != responseId_)return Result::IGNORED;
        if ((frame.data[0] & 0x0FU) != expectedSequence_)
        {
            reset();
            return Result::PROTOCOL_ERROR;
        }
        expectedSequence_ = static_cast<std::uint8_t>(
            (expectedSequence_ + 1U) & 0x0FU);
        for (std::size_t index = 1;
             index < frame.dlc && currentLength_ < totalLength_;
             ++index)
            payload_[currentLength_++] = frame.data[index];
        if (currentLength_ < totalLength_)return Result::IGNORED;

        active_ = false;
        if (!Elm::payloadMatches(
                payload_.data(),currentLength_,request,requestLength))
        {
            reset();
            return Result::IGNORED;
        }
        return Result::COMPLETE;
    }
    return Result::IGNORED;
}

void Diagnostics::Elm::IsoTpAssembler::reset()
{
    totalLength_ = 0;
    currentLength_ = 0;
    responseId_ = 0;
    expectedSequence_ = 1;
    active_ = false;
    payload_.fill(0);
}

const std::uint8_t* Diagnostics::Elm::IsoTpAssembler::payload() const
{
    return payload_.data();
}

std::size_t Diagnostics::Elm::IsoTpAssembler::payloadLength() const
{
    return currentLength_;
}

std::uint32_t Diagnostics::Elm::IsoTpAssembler::responseId() const
{
    return responseId_;
}
