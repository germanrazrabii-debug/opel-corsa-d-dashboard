#pragma once
#include "can_frame.h"
#include "usb/usb_protocol_v2.h"
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <atomic>

namespace Can {
// One task owns TWAI RX, TX completion and recovery.
class SwcanService {
public:
    using Observer = void (*)(const Frame&);
    using Completion = void (*)(const TxRequest&, UsbV2::TxResultCode);
    struct Statistics {
        bool running = false;
        std::uint32_t received = 0, invalidRx = 0, txAccepted = 0;
        std::uint32_t txOk = 0, txFailed = 0, txUnknown = 0;
        std::uint32_t busErrors = 0, rxMissed = 0, rxOverrun = 0;
        std::uint32_t busOff = 0, recoveries = 0, driverErrors = 0;
        std::uint32_t tec = 0, rec = 0;
    };
    static void preparePins();
    bool begin(Observer observer, Completion completion);
    bool submit(const TxRequest& request);
    Statistics statistics() const;
private:
    static void taskEntry(void* context);
    void run();
    bool startDriver();
    bool stopDriver();
    void sampleDriver();
    void drainRx(unsigned limit);
    void finish(UsbV2::TxResultCode code);
    Observer observer_ = nullptr;
    Completion completion_ = nullptr;
    QueueHandle_t requests_ = nullptr;
    std::atomic<bool> started_{false}, ready_{false};
    bool installed_ = false, pending_ = false, everStarted_ = false;
    TxRequest active_{};
    std::uint32_t sequence_ = 0, pendingSince_ = 0;
    std::uint32_t previousErrors_ = 0, previousMissed_ = 0, previousOverrun_ = 0;
    mutable portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
    Statistics stats_{};
};
}
