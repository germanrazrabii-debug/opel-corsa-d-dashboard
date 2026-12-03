#pragma once

#include <Arduino.h>
#include <WiFi.h>
#include <ping/ping_sock.h>

#include <atomic>
#include <cstdint>

namespace Network
{
    class PingService
    {
    public:
        explicit PingService(const IPAddress& target);

        bool begin();
        void update(bool networkConnected);
        bool takeResult(int32_t& milliseconds);

    private:
        static void onSuccess(esp_ping_handle_t handle, void* arguments);
        static void onTimeout(esp_ping_handle_t handle, void* arguments);
        static void onEnd(esp_ping_handle_t handle, void* arguments);

        void storeResult(int32_t milliseconds);

        IPAddress target_;
        esp_ping_handle_t handle_;
        portMUX_TYPE resultMux_;
        int32_t latestMilliseconds_;
        bool resultReady_;
        std::atomic<bool> running_;
    };
}
