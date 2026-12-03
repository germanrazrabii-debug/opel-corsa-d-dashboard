#include "can_wire_codec.h"

#include <algorithm>
#include <cstddef>

namespace
{
void write_u32(std::vector<std::uint8_t>& value,std::size_t offset,std::uint32_t number)
{
    for (std::size_t index = 0; index < sizeof(number); ++index)
        value[offset + index] = static_cast<std::uint8_t>(number >> (index * 8));
}

void write_u64(std::vector<std::uint8_t>& value,std::size_t offset,std::uint64_t number)
{
    for (std::size_t index = 0; index < sizeof(number); ++index)
        value[offset + index] = static_cast<std::uint8_t>(number >> (index * 8));
}

std::uint32_t read_u32(const std::vector<std::uint8_t>& value,std::size_t offset)
{
    std::uint32_t result = 0;
    for (std::size_t index = 0; index < sizeof(result); ++index)
        result |= static_cast<std::uint32_t>(value[offset + index]) << (index * 8);
    return result;
}

std::uint64_t read_u64(const std::vector<std::uint8_t>& value,std::size_t offset)
{
    std::uint64_t result = 0;
    for (std::size_t index = 0; index < sizeof(result); ++index)
        result |= static_cast<std::uint64_t>(value[offset + index]) << (index * 8);
    return result;
}

bool frame_fields_valid(
    std::uint8_t bus,
    std::uint8_t flags,
    std::uint8_t dlc,
    std::uint32_t can_id,
    bool receive_only = false)
{
    return (receive_only ? CorsaCanProtocol::bus_valid(bus) :
                           AppTx::busValid(bus)) &&
           CorsaCanProtocol::dlc_valid(dlc) &&
           CorsaCanProtocol::can_id_valid(can_id,flags);
}

template<typename T>
bool rtr_data_valid(const T& frame)
{
    if ((frame.flags & CorsaCanProtocol::FLAG_RTR) == 0)return true;
    return std::all_of(frame.data.begin(),frame.data.end(),[](std::uint8_t byte)
    {
        return byte == 0;
    });
}

bool tx_status_valid(CorsaCanProtocol::TxStatus status)
{
    return static_cast<std::uint8_t>(status) <=
           static_cast<std::uint8_t>(CorsaCanProtocol::TxStatus::STALE_SESSION);
}
}

bool CAN_WIRE::encode_raw_frame(
    const T_RAW_CAN_Frame& frame,
    std::vector<std::uint8_t>& value)
{
    if (!frame_fields_valid(frame.bus,frame.flags,frame.dlc,frame.can_id,true) ||
        !rtr_data_valid(frame))return false;

    value.assign(CorsaCanProtocol::RawFrame::VALUE_SIZE,0);
    value[CorsaCanProtocol::RawFrame::VERSION_OFFSET] = CorsaCanProtocol::FORMAT_VERSION;
    value[CorsaCanProtocol::RawFrame::BUS_OFFSET] = frame.bus;
    value[CorsaCanProtocol::RawFrame::FLAGS_OFFSET] = frame.flags;
    value[CorsaCanProtocol::RawFrame::DLC_OFFSET] = frame.dlc;
    write_u32(value,CorsaCanProtocol::RawFrame::CAN_ID_OFFSET,frame.can_id);
    write_u64(value,CorsaCanProtocol::RawFrame::TIMESTAMP_US_OFFSET,frame.timestamp_us);
    write_u32(value,CorsaCanProtocol::RawFrame::SEQUENCE_OFFSET,frame.sequence);
    std::copy(frame.data.begin(),frame.data.end(),
              value.begin() + CorsaCanProtocol::RawFrame::DATA_OFFSET);
    return true;
}

bool CAN_WIRE::decode_raw_frame(
    const std::vector<std::uint8_t>& value,
    T_RAW_CAN_Frame& frame)
{
    if (value.size() != CorsaCanProtocol::RawFrame::VALUE_SIZE ||
        value[CorsaCanProtocol::RawFrame::VERSION_OFFSET] !=
            CorsaCanProtocol::FORMAT_VERSION)return false;

    T_RAW_CAN_Frame decoded;
    decoded.bus = value[CorsaCanProtocol::RawFrame::BUS_OFFSET];
    decoded.flags = value[CorsaCanProtocol::RawFrame::FLAGS_OFFSET];
    decoded.dlc = value[CorsaCanProtocol::RawFrame::DLC_OFFSET];
    decoded.can_id = read_u32(value,CorsaCanProtocol::RawFrame::CAN_ID_OFFSET);
    decoded.timestamp_us = read_u64(
        value,CorsaCanProtocol::RawFrame::TIMESTAMP_US_OFFSET);
    decoded.sequence = read_u32(value,CorsaCanProtocol::RawFrame::SEQUENCE_OFFSET);
    std::copy_n(value.begin() + CorsaCanProtocol::RawFrame::DATA_OFFSET,
                decoded.data.size(),decoded.data.begin());

    if (!frame_fields_valid(decoded.bus,decoded.flags,decoded.dlc,decoded.can_id,true) ||
        !rtr_data_valid(decoded))return false;

    frame = decoded;
    return true;
}

bool CAN_WIRE::encode_tx_request(
    const T_CAN_TX_Request& request,
    std::vector<std::uint8_t>& value)
{
    if (request.request_id == 0 ||
        !frame_fields_valid(request.bus,request.flags,request.dlc,request.can_id) ||
        !rtr_data_valid(request))return false;

    value.assign(CorsaCanProtocol::TxRequest::VALUE_SIZE,0);
    value[CorsaCanProtocol::TxRequest::VERSION_OFFSET] = CorsaCanProtocol::FORMAT_VERSION;
    value[CorsaCanProtocol::TxRequest::BUS_OFFSET] = request.bus;
    value[CorsaCanProtocol::TxRequest::FLAGS_OFFSET] = request.flags;
    value[CorsaCanProtocol::TxRequest::DLC_OFFSET] = request.dlc;
    write_u32(value,CorsaCanProtocol::TxRequest::CAN_ID_OFFSET,request.can_id);
    write_u32(value,CorsaCanProtocol::TxRequest::REQUEST_ID_OFFSET,request.request_id);
    std::copy(request.data.begin(),request.data.end(),
              value.begin() + CorsaCanProtocol::TxRequest::DATA_OFFSET);
    return true;
}

bool CAN_WIRE::decode_tx_request(
    const std::vector<std::uint8_t>& value,
    T_CAN_TX_Request& request)
{
    if (value.size() != CorsaCanProtocol::TxRequest::VALUE_SIZE ||
        value[CorsaCanProtocol::TxRequest::VERSION_OFFSET] !=
            CorsaCanProtocol::FORMAT_VERSION)return false;

    T_CAN_TX_Request decoded;
    decoded.bus = value[CorsaCanProtocol::TxRequest::BUS_OFFSET];
    decoded.flags = value[CorsaCanProtocol::TxRequest::FLAGS_OFFSET];
    decoded.dlc = value[CorsaCanProtocol::TxRequest::DLC_OFFSET];
    decoded.can_id = read_u32(value,CorsaCanProtocol::TxRequest::CAN_ID_OFFSET);
    decoded.request_id = read_u32(value,CorsaCanProtocol::TxRequest::REQUEST_ID_OFFSET);
    std::copy_n(value.begin() + CorsaCanProtocol::TxRequest::DATA_OFFSET,
                decoded.data.size(),decoded.data.begin());

    if (decoded.request_id == 0 ||
        !frame_fields_valid(decoded.bus,decoded.flags,decoded.dlc,decoded.can_id) ||
        !rtr_data_valid(decoded))return false;

    request = decoded;
    return true;
}

bool CAN_WIRE::encode_tx_result(
    const T_CAN_TX_Result& result,
    std::vector<std::uint8_t>& value)
{
    if ((!AppTx::busValid(result.bus) &&
         !(result.status == CorsaCanProtocol::TxStatus::INVALID_BUS &&
           CorsaCanProtocol::bus_valid(result.bus))) ||
        (result.request_id == 0 &&
         result.status !=
            CorsaCanProtocol::TxStatus::INVALID_REQUEST_ID) ||
        result.can_id > CorsaCanProtocol::EXTENDED_ID_MAX ||
        !tx_status_valid(result.status))return false;

    const bool has_buffer = result.tx_buffer <= 2;
    if (result.status == CorsaCanProtocol::TxStatus::SENT &&
        (result.bus==2 ? result.tx_buffer!=CorsaCanProtocol::TxResult::NO_TX_BUFFER : !has_buffer))return false;
    if (!has_buffer && result.tx_buffer != CorsaCanProtocol::TxResult::NO_TX_BUFFER)
        return false;

    value.assign(CorsaCanProtocol::TxResult::VALUE_SIZE,0);
    value[CorsaCanProtocol::TxResult::VERSION_OFFSET] = CorsaCanProtocol::FORMAT_VERSION;
    value[CorsaCanProtocol::TxResult::BUS_OFFSET] = result.bus;
    value[CorsaCanProtocol::TxResult::STATUS_OFFSET] =
        static_cast<std::uint8_t>(result.status);
    value[CorsaCanProtocol::TxResult::TX_BUFFER_OFFSET] = result.tx_buffer;
    write_u32(value,CorsaCanProtocol::TxResult::REQUEST_ID_OFFSET,result.request_id);
    write_u32(value,CorsaCanProtocol::TxResult::CAN_ID_OFFSET,result.can_id);
    write_u64(value,CorsaCanProtocol::TxResult::TIMESTAMP_US_OFFSET,result.timestamp_us);
    return true;
}

bool CAN_WIRE::decode_tx_result(
    const std::vector<std::uint8_t>& value,
    T_CAN_TX_Result& result)
{
    if (value.size() != CorsaCanProtocol::TxResult::VALUE_SIZE ||
        value[CorsaCanProtocol::TxResult::VERSION_OFFSET] !=
            CorsaCanProtocol::FORMAT_VERSION)return false;

    T_CAN_TX_Result decoded;
    decoded.bus = value[CorsaCanProtocol::TxResult::BUS_OFFSET];
    decoded.status = static_cast<CorsaCanProtocol::TxStatus>(
        value[CorsaCanProtocol::TxResult::STATUS_OFFSET]);
    decoded.tx_buffer = value[CorsaCanProtocol::TxResult::TX_BUFFER_OFFSET];
    decoded.request_id = read_u32(value,CorsaCanProtocol::TxResult::REQUEST_ID_OFFSET);
    decoded.can_id = read_u32(value,CorsaCanProtocol::TxResult::CAN_ID_OFFSET);
    decoded.timestamp_us = read_u64(
        value,CorsaCanProtocol::TxResult::TIMESTAMP_US_OFFSET);

    const bool has_buffer = decoded.tx_buffer <= 2;
    if ((!AppTx::busValid(decoded.bus) &&
         !(decoded.status == CorsaCanProtocol::TxStatus::INVALID_BUS &&
           CorsaCanProtocol::bus_valid(decoded.bus))) ||
        (decoded.request_id == 0 &&
         decoded.status !=
            CorsaCanProtocol::TxStatus::INVALID_REQUEST_ID) ||
        decoded.can_id > CorsaCanProtocol::EXTENDED_ID_MAX ||
        !tx_status_valid(decoded.status) ||
        (decoded.status == CorsaCanProtocol::TxStatus::SENT &&
         (decoded.bus==2 ? decoded.tx_buffer!=CorsaCanProtocol::TxResult::NO_TX_BUFFER : !has_buffer)) ||
        (!has_buffer && decoded.tx_buffer != CorsaCanProtocol::TxResult::NO_TX_BUFFER))
        return false;

    result = decoded;
    return true;
}

bool CAN_WIRE::encode_bus_lifecycle(
    const T_CAN_BUS_Lifecycle& lifecycle,
    std::vector<std::uint8_t>& value)
{
    if (!AppTx::busValid(lifecycle.bus) ||
        !CorsaCanProtocol::lifecycle_event_valid(lifecycle.event) ||
        !CorsaCanProtocol::lifecycle_state_flags_valid(
            lifecycle.state_flags))
        return false;
    value.assign(CorsaCanProtocol::BusLifecycle::VALUE_SIZE,0);
    value[CorsaCanProtocol::BusLifecycle::VERSION_OFFSET] =
        CorsaCanProtocol::FORMAT_VERSION;
    value[CorsaCanProtocol::BusLifecycle::BUS_OFFSET] = lifecycle.bus;
    value[CorsaCanProtocol::BusLifecycle::EVENT_OFFSET] =
        static_cast<std::uint8_t>(lifecycle.event);
    value[CorsaCanProtocol::BusLifecycle::STATE_FLAGS_OFFSET] =
        lifecycle.state_flags;
    write_u32(
        value,CorsaCanProtocol::BusLifecycle::SEQUENCE_OFFSET,
        lifecycle.sequence);
    write_u32(
        value,CorsaCanProtocol::BusLifecycle::REASON_OFFSET,
        lifecycle.reason);
    write_u64(
        value,CorsaCanProtocol::BusLifecycle::TIMESTAMP_US_OFFSET,
        lifecycle.timestamp_us);
    return true;
}

bool CAN_WIRE::decode_bus_lifecycle(
    const std::vector<std::uint8_t>& value,
    T_CAN_BUS_Lifecycle& lifecycle)
{
    if (value.size() != CorsaCanProtocol::BusLifecycle::VALUE_SIZE ||
        value[CorsaCanProtocol::BusLifecycle::VERSION_OFFSET] !=
            CorsaCanProtocol::FORMAT_VERSION)
        return false;
    T_CAN_BUS_Lifecycle decoded;
    decoded.bus = value[CorsaCanProtocol::BusLifecycle::BUS_OFFSET];
    decoded.event = static_cast<CorsaCanProtocol::BusLifecycleEvent>(
        value[CorsaCanProtocol::BusLifecycle::EVENT_OFFSET]);
    decoded.state_flags =
        value[CorsaCanProtocol::BusLifecycle::STATE_FLAGS_OFFSET];
    decoded.sequence = read_u32(
        value,CorsaCanProtocol::BusLifecycle::SEQUENCE_OFFSET);
    decoded.reason = read_u32(
        value,CorsaCanProtocol::BusLifecycle::REASON_OFFSET);
    decoded.timestamp_us = read_u64(
        value,CorsaCanProtocol::BusLifecycle::TIMESTAMP_US_OFFSET);
    if (!AppTx::busValid(decoded.bus) ||
        !CorsaCanProtocol::lifecycle_event_valid(decoded.event) ||
        !CorsaCanProtocol::lifecycle_state_flags_valid(
            decoded.state_flags))
        return false;
    lifecycle = decoded;
    return true;
}
