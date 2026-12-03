#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_intr_alloc.h>

#include "usb/binary_log_silencer.h"
#include "OTA_UPDATE/OTA.h"
#include "can/can_service.h"
#include "private_config.h"
#include "usb/usb_transport.h"

namespace
{
    constexpr const char* OTA_HOSTNAME = "corsacan-usb-a";
    Usb::Transport usbTransport;
    Can::Service canService(usbTransport);

    void handleUsbTx(const Can::TxRequest& request,void*)
    { canService.submitCoreTx(request); }

    void serviceTaskEntry(void*)
    {
        for (;;)
        {
            usbTransport.update();
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
}

void setup()
{
    gpio_install_isr_service(ESP_INTR_FLAG_LEVEL3 | ESP_INTR_FLAG_IRAM);
    // OTA owns the only Wi-Fi lifecycle; USB remains the only CAN data path.
    (void)OTAService::begin(
        OTA_HOSTNAME,CAN_OTA_PASSWORD,CAN_WIFI_SSID,CAN_WIFI_PASSWORD);
    if (!usbTransport.begin(handleUsbTx,nullptr))return;
    TaskHandle_t serviceTask = nullptr;
    const BaseType_t serviceResult = xTaskCreatePinnedToCore(
        serviceTaskEntry,"usb-service",4096,nullptr,9,&serviceTask,0);
    if (serviceResult != pdPASS || serviceTask == nullptr)
    {
        // No CAN initialization and no reader release occurred in this boot.
        // Reset instead of silently leaving a non-functional control path.
        ESP.restart();
        return;
    }
    if (!canService.begin(nullptr))return;
    canService.releaseReaders();
}

void loop()
{ vTaskDelay(portMAX_DELAY); }
