#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_intr_alloc.h>
#include <esp_timer.h>

#include "usb/binary_log_silencer.h"
#include "OTA_UPDATE/OTA.h"
#include "can/can_service.h"
#include "can/swcan_service.h"
#include "private_config.h"
#include "usb/usb_raw_transport.h"
#include "usb/tx_outcome_code.h"

namespace
{
    constexpr const char* OTA_HOSTNAME = "corsacan-usb-b";
    Can::SwcanService swcanService;
    UsbV2::RawTransport usbTransport;
    Can::Service canService(usbTransport);
    TaskHandle_t serviceTaskHandle = nullptr;

    void observeCanFrame(const Can::Frame& frame)
    { (void)usbTransport.sendCanFrame(frame); }

    void handleUsbTx(const Can::TxRequest& request,void*)
    {
        if (request.frame.bus == Can::Swcan::BUS)
        {
            if (!swcanService.submit(request))
                (void)usbTransport.sendTxResult(
                    UsbV2::TxResultCode::CONTROLLER_REJECTED,0xFFU,
                    request.requestId,request.frame.id,
                    static_cast<std::uint64_t>(esp_timer_get_time()),2U);
            return;
        }
        const Can::TxOutcome outcome = canService.transmit(request.frame);
        const UsbV2::TxResultCode code = UsbV2::txResultCode(outcome);
        (void)usbTransport.sendTxResult(
            code,outcome.txBuffer,request.requestId,request.frame.id,
            outcome.timestampUs != 0U ? outcome.timestampUs :
                static_cast<std::uint64_t>(esp_timer_get_time()));
    }

    void publishUsbHealth()
    {
        static std::uint64_t lastPublishedUs = 0U;
        const std::uint64_t nowUs =
            static_cast<std::uint64_t>(esp_timer_get_time());
        if (nowUs - lastPublishedUs < 1000000U)return;
        lastPublishedUs = nowUs;
        // Alternate per-bus health, respecting the existing 200 B/s budget.
        static bool swcanTurn = false;
        swcanTurn = !swcanTurn;
        if (swcanTurn)
        {
            const auto s = swcanService.statistics();
            const std::uint32_t counters[] = {
                s.rxMissed + s.rxOverrun,
                s.invalidRx,
                0U
            };
            const std::uint8_t flags = s.running
                ? CorsaCanProtocol::BusLifecycle::STATE_ENABLED |
                  CorsaCanProtocol::BusLifecycle::STATE_HEALTHY : 0U;
            (void)usbTransport.sendHealth(counters,3U,s.busOff,s.recoveries,flags,2U);
            return;
        }
        const Can::BusStatistics bus = canService.statistics(1U);
        const Can::RawPipelineStatistics raw =
            canService.rawPipelineStatistics();
        const std::uint32_t counters[] = {
            bus.rxOverflowEvents,
            raw.queueDroppedOldest + raw.enqueueFailures + raw.sendFailures +
                raw.staleFrames,
            bus.healthSliceDeferrals
        };
        std::uint8_t stateFlags = 0U;
        if (canService.busEnabled(1U))stateFlags |=
            CorsaCanProtocol::BusLifecycle::STATE_ENABLED;
        if (canService.busListenOnly(1U))stateFlags |=
            CorsaCanProtocol::BusLifecycle::STATE_LISTEN_ONLY;
        if (bus.initialized)stateFlags |=
            CorsaCanProtocol::BusLifecycle::STATE_HEALTHY;
        (void)usbTransport.sendHealth(
            counters,sizeof(counters) / sizeof(counters[0]),
            bus.busOffEvents,bus.recoveries,stateFlags);
    }

    void serviceTaskEntry(void*)
    {
        for (;;)
        {
            usbTransport.update();
            publishUsbHealth();
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
}

void setup()
{
    Can::SwcanService::preparePins();
    gpio_install_isr_service(ESP_INTR_FLAG_LEVEL3 | ESP_INTR_FLAG_IRAM);
    // Only ArduinoOTA may use Wi-Fi.  It has its own reconnecting task and
    // remains independent of USB/CAN service availability.
    (void)OTAService::begin(
        OTA_HOSTNAME,CAN_OTA_PASSWORD,CAN_WIFI_SSID,CAN_WIFI_PASSWORD);
    if (!usbTransport.begin(handleUsbTx,nullptr))return;
    // Start USB control/discovery before either higher-priority CAN reader.
    // If task creation fails, loop() keeps USB alive, but no CAN driver starts.
    if (xTaskCreatePinnedToCore(serviceTaskEntry,"usb-service",6144,nullptr,
            1,&serviceTaskHandle,0)!=pdPASS)return;
    const bool canStarted = canService.begin(observeCanFrame);
    // SW-CAN availability is independent of a missing/failed MCP2515.
    (void)swcanService.begin(observeCanFrame,
        [](const Can::TxRequest& request,UsbV2::TxResultCode code) {
            (void)usbTransport.sendTxResult(code,0xFFU,request.requestId,
                request.frame.id,static_cast<std::uint64_t>(esp_timer_get_time()),2U);
        });
    if (canStarted)
    {
        canService.releaseReaders();
    }
}

void loop()
{
    if (serviceTaskHandle == nullptr)
    {
        usbTransport.update();
        publishUsbHealth();
        delay(1);
        return;
    }
    vTaskDelay(portMAX_DELAY);
}
