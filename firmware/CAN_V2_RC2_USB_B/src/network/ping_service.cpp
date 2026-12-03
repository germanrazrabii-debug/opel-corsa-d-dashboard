#include "ping_service.h"

#include <lwip/inet.h>

#include "usb/binary_log_silencer.h"

namespace
{
    // 10 ICMP-запросов в секунду не нужны для телеметрии и при временной
    // потере роутера создают лишнюю нагрузку и поток системных ошибок.
    constexpr uint32_t PING_INTERVAL_MS = 1000;
    constexpr uint32_t PING_TIMEOUT_MS = 500;
}

Network::PingService::PingService(const IPAddress& target)
    : target_(target),
      handle_(nullptr),
      resultMux_(portMUX_INITIALIZER_UNLOCKED),
      latestMilliseconds_(-1),
      resultReady_(false),
      running_(false)
{
}

bool Network::PingService::begin()
{
    esp_ping_config_t config = {};
    // One long-lived session is the API's intended mode. Repeatedly starting
    // a count=1 raw socket added control churn and made recovery state harder
    // to reason about.
    config.count = 0;
    config.interval_ms = PING_INTERVAL_MS;
    config.timeout_ms = PING_TIMEOUT_MS;
    config.data_size = 32;
    config.tos = 0;
    config.ttl = 64;
    config.task_stack_size = 3072;
    config.task_prio = 2;
    config.interface = 0;

    const String targetText = target_.toString();
    if (!ipaddr_aton(targetText.c_str(), &config.target_addr)) {
        Serial.println("[PING] Ошибка адреса роутера");
        return false;
    }

    esp_ping_callbacks_t callbacks = {};
    callbacks.cb_args = this;
    callbacks.on_ping_success = onSuccess;
    callbacks.on_ping_timeout = onTimeout;
    callbacks.on_ping_end = onEnd;

    const esp_err_t result = esp_ping_new_session(
        &config,
        &callbacks,
        &handle_
    );

    if (result != ESP_OK) {
        Serial.printf("[PING] Ошибка создания сессии: %d\n", result);
        handle_ = nullptr;
        return false;
    }

    return true;
}

void Network::PingService::update(bool networkConnected)
{
    if (handle_ == nullptr)return;

    if (networkConnected && !running_) {
        running_ = true;
        if (esp_ping_start(handle_) != ESP_OK) {
            running_ = false;
            storeResult(-1);
        }
    }
    else if (!networkConnected && running_) {
        // onEnd() clears running_ after the current bounded recv timeout.
        if (esp_ping_stop(handle_) != ESP_OK) {
            running_ = false;
            storeResult(-1);
        }
    }
}

bool Network::PingService::takeResult(int32_t& milliseconds)
{
    portENTER_CRITICAL(&resultMux_);
    const bool ready = resultReady_;
    if (ready) {
        milliseconds = latestMilliseconds_;
        resultReady_ = false;
    }
    portEXIT_CRITICAL(&resultMux_);
    return ready;
}

void Network::PingService::onSuccess(
    esp_ping_handle_t handle,
    void* arguments
)
{
    PingService* service = static_cast<PingService*>(arguments);
    uint32_t elapsedMs = 0;

    if (service != nullptr &&
        esp_ping_get_profile(
            handle,
            ESP_PING_PROF_TIMEGAP,
            &elapsedMs,
            sizeof(elapsedMs)) == ESP_OK) {
        service->storeResult(static_cast<int32_t>(elapsedMs));
    }
}

void Network::PingService::onTimeout(esp_ping_handle_t, void* arguments)
{
    PingService* service = static_cast<PingService*>(arguments);
    if (service != nullptr) {
        service->storeResult(-1);
    }
}

void Network::PingService::onEnd(esp_ping_handle_t, void* arguments)
{
    PingService* service = static_cast<PingService*>(arguments);
    if (service != nullptr) {
        service->running_ = false;
    }
}

void Network::PingService::storeResult(int32_t milliseconds)
{
    portENTER_CRITICAL(&resultMux_);
    latestMilliseconds_ = milliseconds;
    resultReady_ = true;
    portEXIT_CRITICAL(&resultMux_);
}
