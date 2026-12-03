#include "command_handler.h"

#include "can/can_service.h"
#include "protocol/can_wire.h"
#include "telemetry/ids.h"

#include <Arduino.h>

#include "usb/binary_log_silencer.h"

bool Commands::handlePacket(
    const Protocol::Packet& packet,
    Can::Service& canService,
    std::uint32_t sessionGeneration)
{
    if (packet.id != TelemetryIds::CAN_TX_REQUEST) {
        Serial.printf("[CMD] Запрещённый входной ID=0x%04X\n",packet.id);
        return false;
    }

    Can::TxRequest request;
    if (!Protocol::decodeTxRequestValue(packet.value,request)) {
        Serial.println("[CMD] Повреждён CAN_TX_REQUEST");
        return false;
    }
    request.sessionGeneration = sessionGeneration;

    Serial.printf(
        "[CMD] CAN TX request=%lu bus=%u id=%08lX dlc=%u\n",
        static_cast<unsigned long>(request.requestId),
        static_cast<unsigned>(request.frame.bus),
        static_cast<unsigned long>(request.frame.id),
        static_cast<unsigned>(request.frame.dlc));
    canService.submitCoreTx(request);
    return true;
}
