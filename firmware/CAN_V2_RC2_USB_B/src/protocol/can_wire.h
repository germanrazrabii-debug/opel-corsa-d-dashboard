#pragma once

#include "can/can_frame.h"

#include <cstdint>
#include <vector>

namespace Protocol
{
    bool encodeRawCanValue(
        const Can::Frame& frame,std::vector<std::uint8_t>& value);
    bool encodeRawCanValue(
        const Can::Frame& frame,std::uint8_t* value,std::size_t capacity);
    bool decodeTxRequestValue(
        const std::vector<std::uint8_t>& value,Can::TxRequest& request);
    bool encodeTxResultValue(
        const Can::TxResult& result,std::vector<std::uint8_t>& value);
    bool encodeTxResultValue(
        const Can::TxResult& result,std::uint8_t* value,std::size_t capacity);
    bool encodeBusLifecycleValue(
        const Can::BusLifecycle& lifecycle,
        std::uint8_t* value,
        std::size_t capacity);
}
