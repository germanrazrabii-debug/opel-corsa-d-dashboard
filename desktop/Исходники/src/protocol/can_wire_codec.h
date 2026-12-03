#pragma once

#include "../can/can_types.h"

#include <cstdint>
#include <vector>

namespace CAN_WIRE
{
bool encode_raw_frame(const T_RAW_CAN_Frame& frame,std::vector<std::uint8_t>& value);
bool decode_raw_frame(const std::vector<std::uint8_t>& value,T_RAW_CAN_Frame& frame);

bool encode_tx_request(const T_CAN_TX_Request& request,std::vector<std::uint8_t>& value);
bool decode_tx_request(const std::vector<std::uint8_t>& value,T_CAN_TX_Request& request);

bool encode_tx_result(const T_CAN_TX_Result& result,std::vector<std::uint8_t>& value);
bool decode_tx_result(const std::vector<std::uint8_t>& value,T_CAN_TX_Result& result);

bool encode_bus_lifecycle(
    const T_CAN_BUS_Lifecycle& lifecycle,
    std::vector<std::uint8_t>& value);
bool decode_bus_lifecycle(
    const std::vector<std::uint8_t>& value,
    T_CAN_BUS_Lifecycle& lifecycle);
}
