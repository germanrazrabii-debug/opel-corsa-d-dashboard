#include "OTA.h"

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <MD5Builder.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_ota_ops.h>

#include <cstring>

namespace
{
    constexpr size_t HOSTNAME_CAPACITY = 64;
    constexpr size_t PASSWORD_HASH_CAPACITY = 33;
    constexpr uint16_t OTA_PORT = 3232;
    constexpr uint32_t OTA_TIMEOUT_MS = 5000;
    constexpr uint32_t NETWORK_STABLE_MS = 500;
    constexpr uint32_t ONLINE_POLL_MS = 20;
    constexpr uint32_t OFFLINE_POLL_MS = 250;
    constexpr uint32_t WIFI_RETRY_MS = 10000;
    constexpr uint32_t OTA_BIND_RETRY_MS = 5000;
    constexpr uint32_t OTA_TASK_STACK_SIZE = 6144;
    constexpr UBaseType_t OTA_TASK_PRIORITY = 5;
    constexpr BaseType_t OTA_TASK_CORE = 0;

    enum class ServiceState : uint8_t
    {
        stopped,
        starting,
        waitingForNetwork,
        listeningUnverified,
        updating,
        failed
    };

    ArduinoOTAClass ota;
    TaskHandle_t otaTaskHandle = nullptr;
    portMUX_TYPE stateMux = portMUX_INITIALIZER_UNLOCKED;

    ServiceState serviceState = ServiceState::stopped;
    bool configurationStored = false;
    char configuredHostname[HOSTNAME_CAPACITY] = {};
    char configuredPasswordHash[PASSWORD_HASH_CAPACITY] = {};
    const char* configuredWifiSsid = nullptr;
    const char* configuredWifiPassword = nullptr;

    void setState(ServiceState state)
    {
        portENTER_CRITICAL(&stateMux);
        serviceState = state;
        portEXIT_CRITICAL(&stateMux);
    }

    ServiceState getState()
    {
        portENTER_CRITICAL(&stateMux);
        const ServiceState state = serviceState;
        portEXIT_CRITICAL(&stateMux);
        return state;
    }

    bool isValidAddress(const IPAddress& address)
    {
        const uint32_t value = static_cast<uint32_t>(address);
        return value != 0U && value != 0xFFFFFFFFU;
    }

    bool networkIsReady()
    {
        const wifi_mode_t mode = WiFi.getMode();

        const bool stationEnabled =
            mode == WIFI_MODE_STA || mode == WIFI_MODE_APSTA;
        if (stationEnabled &&
            WiFi.status() == WL_CONNECTED &&
            isValidAddress(WiFi.localIP())) {
            return true;
        }

        const bool accessPointEnabled =
            mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA;
        return accessPointEnabled && isValidAddress(WiFi.softAPIP());
    }

    void makeHostname(const char* requested, char* result)
    {
        size_t written = 0;

        if (requested != nullptr) {
            for (size_t index = 0;
                 requested[index] != '\0' && written < HOSTNAME_CAPACITY - 1;
                 ++index) {
                char character = requested[index];

                if (character >= 'A' && character <= 'Z') {
                    character = static_cast<char>(character - 'A' + 'a');
                }

                const bool alphaNumeric =
                    (character >= 'a' && character <= 'z') ||
                    (character >= '0' && character <= '9');

                if (!alphaNumeric && character != '-') {
                    character = '-';
                }

                if (character == '-' &&
                    (written == 0 || result[written - 1] == '-')) {
                    continue;
                }

                result[written++] = character;
            }
        }

        while (written > 0 && result[written - 1] == '-') {
            --written;
        }
        result[written] = '\0';

        if (written == 0) {
            const uint64_t chipId = ESP.getEfuseMac();
            snprintf(
                result,
                HOSTNAME_CAPACITY,
                "esp32-%04x%08lx",
                static_cast<unsigned>((chipId >> 32U) & 0xFFFFU),
                static_cast<unsigned long>(chipId & 0xFFFFFFFFU)
            );
        }
    }

    void makePasswordHash(const char* password, char* result)
    {
        MD5Builder md5;
        md5.begin();
        md5.add(password);
        md5.calculate();
        md5.toString().toCharArray(result, PASSWORD_HASH_CAPACITY);
    }

    void configureCallbacks()
    {
        ota.onStart([]() {
            // Only firmware updates are allowed. A filesystem update is not
            // atomic and can leave the device without a usable filesystem.
            if (ota.getCommand() != U_FLASH) {
                Update.abort();
                return;
            }

            setState(ServiceState::updating);
        });

        ota.onEnd([]() {
            setState(ServiceState::listeningUnverified);
        });

        ota.onProgress([](unsigned int, unsigned int) {
            // Deliberately quiet: printing every packet can stall an upload.
        });

        ota.onError([](ota_error_t error) {
            if (Update.isRunning()) {
                Update.abort();
            }

            setState(ServiceState::listeningUnverified);
            (void)error;
        });
    }

    void otaTask(void*)
    {
        bool bindAttempted = false;
        uint32_t lastBindAttemptMs = 0;
        bool networkStableTimerStarted = false;
        uint32_t networkReadySince = 0;
        uint32_t lastWifiAttemptMs = 0;

        WiFi.persistent(false);
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        WiFi.begin(configuredWifiSsid,configuredWifiPassword);
        lastWifiAttemptMs = millis();

        setState(ServiceState::waitingForNetwork);

        for (;;) {
            if (!networkIsReady()) {
                // This worker also runs handle() synchronously: never tear
                // down a socket while an update is active.
                if (getState() != ServiceState::updating &&
                    !Update.isRunning() && bindAttempted) {
                    ota.end();
                    bindAttempted = false;
                }
                const uint32_t now = millis();
                if (static_cast<uint32_t>(now-lastWifiAttemptMs) >=
                    WIFI_RETRY_MS) {
                    WiFi.disconnect(false,false);
                    WiFi.begin(configuredWifiSsid,configuredWifiPassword);
                    lastWifiAttemptMs = now;
                }
                networkStableTimerStarted = false;
                if (getState() != ServiceState::updating) {
                    setState(ServiceState::waitingForNetwork);
                }
                vTaskDelay(pdMS_TO_TICKS(OFFLINE_POLL_MS));
                continue;
            }

            if (!networkStableTimerStarted) {
                networkStableTimerStarted = true;
                networkReadySince = millis();
            }

            if (static_cast<uint32_t>(millis() - networkReadySince) <
                NETWORK_STABLE_MS) {
                vTaskDelay(pdMS_TO_TICKS(ONLINE_POLL_MS));
                continue;
            }

            const uint32_t now = millis();
            if (getState() != ServiceState::updating &&
                !Update.isRunning() &&
                (!bindAttempted ||
                 static_cast<uint32_t>(now - lastBindAttemptMs) >=
                    OTA_BIND_RETRY_MS)) {
                // Arduino-ESP32 2.0.17: begin() returns void, retries a failed
                // UDP bind, and is a no-op once initialized. Limit retries to
                // one per 5 s; no public API can prove the bind succeeded.
                ota.begin();
                bindAttempted = true;
                lastBindAttemptMs = now;
                setState(ServiceState::listeningUnverified);
            }

            ota.handle();
            vTaskDelay(pdMS_TO_TICKS(ONLINE_POLL_MS));
        }
    }
}

bool OTAService::begin(
    const char* hostname,const char* password,
    const char* wifiSsid,const char* wifiPassword)
{
    if (password == nullptr || password[0] == '\0' ||
        wifiSsid == nullptr || wifiSsid[0] == '\0' ||
        wifiPassword == nullptr) {
        return false;
    }

    if (esp_ota_get_next_update_partition(nullptr) == nullptr) {
        return false;
    }

    char normalizedHostname[HOSTNAME_CAPACITY] = {};
    char passwordHash[PASSWORD_HASH_CAPACITY] = {};
    makeHostname(hostname, normalizedHostname);
    makePasswordHash(password, passwordHash);

    portENTER_CRITICAL(&stateMux);

    if (configurationStored) {
        const bool sameConfiguration =
            strcmp(configuredHostname, normalizedHostname) == 0 &&
            strcmp(configuredPasswordHash, passwordHash) == 0;

        if (!sameConfiguration ||
            (serviceState != ServiceState::failed &&
             serviceState != ServiceState::stopped)) {
            portEXIT_CRITICAL(&stateMux);
            return sameConfiguration;
        }
    } else {
        memcpy(
            configuredHostname,
            normalizedHostname,
            sizeof(configuredHostname)
        );
        memcpy(
            configuredPasswordHash,
            passwordHash,
            sizeof(configuredPasswordHash)
        );
        configurationStored = true;
        configuredWifiSsid = wifiSsid;
        configuredWifiPassword = wifiPassword;
    }

    serviceState = ServiceState::starting;
    portEXIT_CRITICAL(&stateMux);

    ota.setHostname(configuredHostname);
    ota.setPasswordHash(configuredPasswordHash);
    ota.setPort(OTA_PORT);
    ota.setTimeout(static_cast<int>(OTA_TIMEOUT_MS));
    ota.setRebootOnSuccess(true);
    ota.setMdnsEnabled(true);
    configureCallbacks();

    // Keep the authenticated repair channel off the CAN/TCP worker core.
    // A saturated CAN reader must never make the next OTA repair impossible.
    const BaseType_t result = xTaskCreatePinnedToCore(
        otaTask,
        "OTA_Update",
        OTA_TASK_STACK_SIZE,
        nullptr,
        OTA_TASK_PRIORITY,
        &otaTaskHandle,
        OTA_TASK_CORE
    );

    if (result != pdPASS) {
        otaTaskHandle = nullptr;
        setState(ServiceState::failed);
        return false;
    }

    return true;
}

bool OTAService::isUpdating()
{
    return getState() == ServiceState::updating;
}

std::uint32_t OTAService::taskStackHighWaterBytes()
{
    return otaTaskHandle == nullptr ? 0U : static_cast<std::uint32_t>(
        uxTaskGetStackHighWaterMark(otaTaskHandle));
}
