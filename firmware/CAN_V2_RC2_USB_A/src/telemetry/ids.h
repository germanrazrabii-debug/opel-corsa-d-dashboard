#pragma once

#include <telemetry_ids.h>

#include <cstddef>
#include <cstdint>

namespace TelemetryIds
{
    // Служебная проверка типов и размеров VALUE.
    bool isKnown(uint16_t id);
    bool isInt32(uint16_t id);
    bool isUint8(uint16_t id);
    bool isUint32(uint16_t id);
    bool isUint64(uint16_t id);
    bool isDouble(uint16_t id);
    bool isString(uint16_t id);
    bool isBinary(uint16_t id);
    bool isValidLength(uint16_t id, size_t length);
}
