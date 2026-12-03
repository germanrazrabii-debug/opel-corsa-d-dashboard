#pragma once

#include "can/can_frame.h"
#include "can/can_service.h"
#include "fuel_level_poller.h"
#include "network/production_writer.h"

#include <Arduino.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <cstddef>
#include <cstdint>
#include <atomic>

namespace Diagnostics
{
    class Service
    {
    public:
        explicit Service(Can::Service& canService);
        bool begin();
        void update();
        static void observeCanFrame(const Can::Frame& frame);

        bool elmConnected() const;
        bool elmEchoEnabled() const;
        bool elmLinefeedsEnabled() const;
        bool elmSpacesEnabled() const;
        bool elmHeadersEnabled() const;
        std::uint32_t elmRequestId() const;
        bool elmFilterEnabled() const;
        bool elmFilterExplicit() const;
        std::uint32_t elmFilterId() const;
        std::uint32_t elmTimeoutMs() const;
        bool gvretStreamAllowed() const;
        bool gvretBinaryMode() const;
        std::uint32_t gvretUnsupportedRtrFrames() const;
        std::uint32_t elmTaskStackHighWaterBytes() const;
        std::uint32_t gvretTaskStackHighWaterBytes() const;
        std::uint8_t fuelLevelPercent() const;

    private:
        struct GvretParser
        {
            bool binaryMode = false;
            bool waitingForCommand = false;
            bool commandValid = false;
            std::uint8_t command = 0;
            std::uint8_t buffer[64]{};
            std::size_t offset = 0;
            std::size_t expectedLength = 0;
            bool expectedKnown = false;
        };

        struct PendingSocketWrite
        {
            bool active = false;
            bool rawFrame = false;
            std::uint32_t capturedAtMs = 0;
            std::size_t length = 0;
            std::uint8_t bytes[80]{};
            Network::Detail::ProductionWriter writer{2,1000,2000};
        };

        void enqueueFrame(const Can::Frame& frame);
        void elmLoop();
        void gvretLoop();
        void acceptElmClient();
        void processElmInput();
        void handleElmCommand(const char* rawCommand);
        bool handleElmAtCommand(const char* command);
        void handleElmObdCommand(const char* command);
        bool sendElmRequest(const std::uint8_t* request,std::size_t length);
        bool waitElmResponse(
            const std::uint8_t* request,std::size_t requestLength,
            std::uint8_t* payload,std::size_t& payloadLength,
            std::uint32_t& responseId);
        bool sendElmFlowControl(std::uint32_t responseId);
        bool elmResponseIdAccepted(std::uint32_t id) const;
        void elmWriteLine(const char* text);
        void elmWritePrompt();
        void elmWritePayload(
            std::uint32_t responseId,
            const std::uint8_t* payload,std::size_t length);
        void resetElmSettings();

        void acceptGvretClient();
        void processGvretInput();
        void drainGvretFrames();
        void resetGvretParser();
        void beginGvretCommand(std::uint8_t command);
        void processGvretPayloadByte(std::uint8_t value);
        void handleGvretCommand(
            std::uint8_t command,
            const std::uint8_t* payload,std::size_t length);
        void sendGvretReply(
            std::uint8_t command,
            const std::uint8_t* payload,std::size_t length);
        void sendGvretFrame(const Can::Frame& frame);
        bool flushGvretWrite();
        bool writeSocketFully(
            WiFiClient& client,
            const std::uint8_t* bytes,
            std::size_t length,
            std::uint32_t timeoutMs);
        void updateFuelPoller();
        void acceptFuelResponse(const Can::Frame& frame);
        void completeFuelTransmit(const Can::TxOutcome& outcome);
        static void fuelTransmitCompleted(const Can::TxOutcome& outcome);
        static void elmTaskEntry(void* parameter);
        static void gvretTaskEntry(void* parameter);

        Can::Service& canService_;
        WiFiServer elmServer_;
        WiFiServer gvretServer_;
        WiFiClient elmClient_;
        WiFiClient gvretClient_;
        QueueHandle_t elmQueue_ = nullptr;
        QueueHandle_t gvretQueue_ = nullptr;
        SemaphoreHandle_t elmQueueMutex_ = nullptr;
        SemaphoreHandle_t gvretQueueMutex_ = nullptr;
        TaskHandle_t elmTask_ = nullptr;
        TaskHandle_t gvretTask_ = nullptr;

        std::atomic<bool> elmConnected_{false};
        std::atomic<bool> elmCaptureActive_{false};
        std::atomic<bool> elmEcho_{false};
        std::atomic<bool> elmLinefeeds_{false};
        std::atomic<bool> elmSpaces_{true};
        std::atomic<bool> elmHeaders_{false};
        std::atomic<std::uint32_t> elmRequestId_{0x7E0};
        std::atomic<bool> elmFilterEnabled_{true};
        std::atomic<bool> elmFilterExplicit_{false};
        std::atomic<std::uint32_t> elmFilterId_{0x7E8};
        std::atomic<std::uint32_t> elmTimeoutMs_{80};
        char elmCommand_[80]{};
        std::size_t elmCommandLength_ = 0;

        GvretParser gvretParser_;
        PendingSocketWrite gvretPending_;
        std::uint32_t gvretGeneration_ = 0;
        std::atomic<bool> gvretStreamAllowed_{false};
        std::atomic<bool> gvretBinaryModeMirror_{false};
        std::uint32_t gvretEnableAtMs_ = 0;
        std::atomic<std::uint32_t> elmDroppedOldest_{0};
        std::atomic<std::uint32_t> gvretDroppedOldest_{0};
        std::atomic<std::uint32_t> gvretUnsupportedRtrFrames_{0};
        FuelLevelPoller fuelPoller_;
        portMUX_TYPE fuelPollerMux_ = portMUX_INITIALIZER_UNLOCKED;
        std::atomic<std::uint8_t> fuelLevelPercent_{0};

        static Service* instance_;
    };
}
