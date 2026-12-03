#pragma once

#include <cstdint>

namespace OTAService
{
    // Starts a self-contained OTA worker. It is safe to call before Wi-Fi is
    // available and safe to call repeatedly with the same arguments.
    // True confirms worker creation/configuration only. ArduinoOTA's void
    // begin() cannot prove UDP readiness; the worker retries at a bounded rate.
    bool begin(
        const char* hostname,const char* password,
        const char* wifiSsid,const char* wifiPassword);

    bool isUpdating();

    // ESP-IDF reports this value in bytes (not vanilla FreeRTOS words).
    std::uint32_t taskStackHighWaterBytes();
}
