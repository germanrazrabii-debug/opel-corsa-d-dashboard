#pragma once

#include "can/mcp2515_driver.h"
#include "usb/usb_protocol_v2.h"

namespace UsbV2
{
inline TxResultCode txResultCode(const Can::TxOutcome& outcome)
{
    if (outcome.delivery==Can::TxDelivery::SENT)return TxResultCode::SENT;
    if (outcome.delivery==Can::TxDelivery::UNKNOWN)return TxResultCode::DELIVERY_UNKNOWN;
    return TxResultCode::CONTROLLER_REJECTED;
}
}
