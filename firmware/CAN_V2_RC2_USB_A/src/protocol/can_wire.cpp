#include "can_wire.h"

#include <can_protocol.h>

namespace
{
    void writeU32(
        std::uint8_t* value,
        std::size_t offset,
        std::uint32_t number)
    {
        for (std::size_t index = 0; index < 4; ++index)
            value[offset + index] = static_cast<std::uint8_t>(
                (number >> (index * 8)) & 0xFFU);
    }

    void writeU64(
        std::uint8_t* value,
        std::size_t offset,
        std::uint64_t number)
    {
        for (std::size_t index = 0; index < 8; ++index)
            value[offset + index] = static_cast<std::uint8_t>(
                (number >> (index * 8)) & 0xFFU);
    }

    std::uint32_t readU32(
        const std::vector<std::uint8_t>& value,
        std::size_t offset)
    {
        std::uint32_t number = 0;
        for (std::size_t index = 0; index < 4; ++index)
            number |= static_cast<std::uint32_t>(value[offset + index]) <<
                      (index * 8);
        return number;
    }
}

bool Protocol::encodeRawCanValue(
    const Can::Frame& frame,
    std::vector<std::uint8_t>& value)
{
    value.assign(CorsaCanProtocol::RawFrame::VALUE_SIZE,0);
    return encodeRawCanValue(frame,value.data(),value.size());
}

bool Protocol::encodeRawCanValue(
    const Can::Frame& frame,
    std::uint8_t* value,
    std::size_t capacity)
{
    if (!Can::frameValid(frame) || value == nullptr ||
        capacity < CorsaCanProtocol::RawFrame::VALUE_SIZE)return false;

    for (std::size_t index = 0;
         index < CorsaCanProtocol::RawFrame::VALUE_SIZE;
         ++index)value[index] = 0;
    value[CorsaCanProtocol::RawFrame::VERSION_OFFSET] =
        CorsaCanProtocol::FORMAT_VERSION;
    value[CorsaCanProtocol::RawFrame::BUS_OFFSET] = frame.bus;
    value[CorsaCanProtocol::RawFrame::FLAGS_OFFSET] = frame.flags;
    value[CorsaCanProtocol::RawFrame::DLC_OFFSET] = frame.dlc;
    writeU32(value,CorsaCanProtocol::RawFrame::CAN_ID_OFFSET,frame.id);
    writeU64(
        value,CorsaCanProtocol::RawFrame::TIMESTAMP_US_OFFSET,
        frame.timestampUs);
    writeU32(
        value,CorsaCanProtocol::RawFrame::SEQUENCE_OFFSET,
        frame.sequence);
    for (std::size_t index = 0; index < frame.data.size(); ++index)
        value[CorsaCanProtocol::RawFrame::DATA_OFFSET + index] =
            frame.data[index];
    return true;
}

bool Protocol::decodeTxRequestValue(
    const std::vector<std::uint8_t>& value,
    Can::TxRequest& request)
{
    if (value.size() != CorsaCanProtocol::TxRequest::VALUE_SIZE ||
        value[CorsaCanProtocol::TxRequest::VERSION_OFFSET] !=
            CorsaCanProtocol::FORMAT_VERSION)
        return false;

    Can::TxRequest decoded;
    decoded.frame.bus = value[CorsaCanProtocol::TxRequest::BUS_OFFSET];
    decoded.frame.flags = value[CorsaCanProtocol::TxRequest::FLAGS_OFFSET];
    decoded.frame.dlc = value[CorsaCanProtocol::TxRequest::DLC_OFFSET];
    decoded.frame.id = readU32(
        value,CorsaCanProtocol::TxRequest::CAN_ID_OFFSET);
    decoded.requestId = readU32(
        value,CorsaCanProtocol::TxRequest::REQUEST_ID_OFFSET);
    for (std::size_t index = 0; index < decoded.frame.data.size(); ++index)
        decoded.frame.data[index] =
            value[CorsaCanProtocol::TxRequest::DATA_OFFSET + index];

    request = decoded;
    return true;
}

bool Protocol::encodeTxResultValue(
    const Can::TxResult& result,
    std::vector<std::uint8_t>& value)
{
    value.assign(CorsaCanProtocol::TxResult::VALUE_SIZE,0);
    return encodeTxResultValue(result,value.data(),value.size());
}

bool Protocol::encodeTxResultValue(
    const Can::TxResult& result,
    std::uint8_t* value,
    std::size_t capacity)
{
    const std::uint8_t status = static_cast<std::uint8_t>(result.status);
    if (value == nullptr || capacity < CorsaCanProtocol::TxResult::VALUE_SIZE ||
        (!CorsaCanProtocol::active_bus_valid(result.bus) &&
         !(result.status == CorsaCanProtocol::TxStatus::INVALID_BUS &&
           CorsaCanProtocol::bus_valid(result.bus))) ||
        result.canId > CorsaCanProtocol::EXTENDED_ID_MAX ||
        status > static_cast<std::uint8_t>(
            CorsaCanProtocol::TxStatus::STALE_SESSION) ||
        (result.requestId == 0 &&
         result.status !=
            CorsaCanProtocol::TxStatus::INVALID_REQUEST_ID) ||
        (result.txBuffer != CorsaCanProtocol::TxResult::NO_TX_BUFFER &&
         result.txBuffer > 2) ||
        (result.status == CorsaCanProtocol::TxStatus::SENT &&
         result.txBuffer == CorsaCanProtocol::TxResult::NO_TX_BUFFER))
        return false;

    for (std::size_t index = 0;
         index < CorsaCanProtocol::TxResult::VALUE_SIZE;
         ++index)value[index] = 0;
    value[CorsaCanProtocol::TxResult::VERSION_OFFSET] =
        CorsaCanProtocol::FORMAT_VERSION;
    value[CorsaCanProtocol::TxResult::BUS_OFFSET] = result.bus;
    value[CorsaCanProtocol::TxResult::STATUS_OFFSET] = status;
    value[CorsaCanProtocol::TxResult::TX_BUFFER_OFFSET] = result.txBuffer;
    writeU32(
        value,CorsaCanProtocol::TxResult::REQUEST_ID_OFFSET,
        result.requestId);
    writeU32(
        value,CorsaCanProtocol::TxResult::CAN_ID_OFFSET,
        result.canId);
    writeU64(
        value,CorsaCanProtocol::TxResult::TIMESTAMP_US_OFFSET,
        result.timestampUs);
    return true;
}

bool Protocol::encodeBusLifecycleValue(
    const Can::BusLifecycle& lifecycle,
    std::uint8_t* value,
    std::size_t capacity)
{
    if (value == nullptr ||
        capacity < CorsaCanProtocol::BusLifecycle::VALUE_SIZE ||
        !CorsaCanProtocol::active_bus_valid(lifecycle.bus) ||
        !CorsaCanProtocol::lifecycle_event_valid(lifecycle.event) ||
        !CorsaCanProtocol::lifecycle_state_flags_valid(
            lifecycle.stateFlags))
        return false;

    for (std::size_t index = 0;
         index < CorsaCanProtocol::BusLifecycle::VALUE_SIZE;
         ++index)
        value[index] = 0;
    value[CorsaCanProtocol::BusLifecycle::VERSION_OFFSET] =
        CorsaCanProtocol::FORMAT_VERSION;
    value[CorsaCanProtocol::BusLifecycle::BUS_OFFSET] = lifecycle.bus;
    value[CorsaCanProtocol::BusLifecycle::EVENT_OFFSET] =
        static_cast<std::uint8_t>(lifecycle.event);
    value[CorsaCanProtocol::BusLifecycle::STATE_FLAGS_OFFSET] =
        lifecycle.stateFlags;
    writeU32(
        value,CorsaCanProtocol::BusLifecycle::SEQUENCE_OFFSET,
        lifecycle.sequence);
    writeU32(
        value,CorsaCanProtocol::BusLifecycle::REASON_OFFSET,
        lifecycle.reason);
    writeU64(
        value,CorsaCanProtocol::BusLifecycle::TIMESTAMP_US_OFFSET,
        lifecycle.timestampUs);
    return true;
}
