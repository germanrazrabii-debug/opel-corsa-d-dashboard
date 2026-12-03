#pragma once

#include "can/can_frame.h"
#include "usb/usb_protocol_v2.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace Usb
{
#ifndef CAN_USB_BAUD
#define CAN_USB_BAUD 1500000UL
#endif

    enum class TxResultCode : std::uint8_t
    {
        SENT = 0,
        INVALID_REQUEST = 1,
        TOKEN_REJECTED = 2,
        NOT_WHITELISTED = 3,
        UNSUPPORTED_BUS = 4,
        CONTROLLER_REJECTED = 5,
        BACKPRESSURED = 6,
        DELIVERY_UNKNOWN = 7
    };

    struct Statistics
    {
        std::uint32_t queueDrops = 0;
        std::uint32_t controlDrops = 0;
        std::uint32_t criticalOverruns = 0;
        std::uint32_t controlDeferred = 0;
        std::uint32_t uartDrops = 0;
        std::uint32_t partialWrites = 0;
        std::uint32_t currentQueueDepth = 0;
        std::uint32_t maxQueueDepth = 0;
        std::uint32_t writerMaxLatencyMs = 0;
        std::uint32_t writerLateCount = 0;
        std::uint32_t uartBytesWritten = 0;
        std::uint32_t uartWriteAttempts = 0;
        std::uint32_t uartWriteFailures = 0;
        std::uint32_t queueHighWatermark = 0;
        std::uint32_t txAccepted = 0;
        std::uint32_t txRejected = 0;
        std::uint32_t txResults = 0;
        std::uint32_t txAdmissionBackpressure = 0;
        std::uint32_t protocolDiagnostics = 0;
        std::uint32_t unreservedTxResults = 0;
        UsbV2::ParserStatistics parser;
    };

    using TxRequestHandler = void (*)(const Can::TxRequest&,void* context);

    class Transport
    {
    public:
        static constexpr std::uint32_t BAUD = CAN_USB_BAUD;

        bool begin(TxRequestHandler handler,void* context);
        void update();
        bool sendCanFrame(const Can::Frame& frame);
        bool sendHealth(
            std::uint8_t bus,
            const std::uint32_t* counters,
            std::size_t counterCount,
            std::uint64_t timestampUs,
            std::uint32_t busOffEvents,
            std::uint32_t recoveries,
            std::uint8_t stateFlags);
        bool sendTxResult(
            std::uint8_t bus,
            TxResultCode code,
            std::uint8_t txBuffer,
            std::uint32_t correlationId,
            std::uint32_t canId,
            std::uint64_t timestampUs);
        bool sendLifecycle(
            std::uint8_t bus,
            std::uint8_t event,
            std::uint8_t stateFlags,
            std::uint32_t sequence,
            std::uint32_t reason,
            std::uint64_t timestampUs);
        std::uint64_t bootId() const { return authorization_.bootEpoch; }
        std::uint64_t hardwareId() const { return hardwareId_; }
        std::uint64_t txToken() const { return authorization_.sessionToken; }
        std::uint32_t connectionGeneration() const
        {
            return UsbV2::sessionGeneration(authorization_.bootEpoch);
        }
        bool isConnected() const { return true; }
        Statistics statistics() const;
        static bool helloDue(std::uint32_t now,std::uint32_t last)
        { return static_cast<std::uint32_t>(now-last)>=5000U; }

    private:
        struct EncodedRecord
        {
            std::uint8_t length = 0U;
            std::uint8_t kind = 0U;
            // A deferred critical record may already have consumed the
            // current rolling-window allowance before the UART queue filled.
            // Preserve that fact so draining it never charges the window a
            // second time.
            bool budgetCharged = false;
            bool txResultReservation = false;
            std::uint32_t resultCorrelationId = 0U;
            std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> bytes{};
        };

        static void writerTaskEntry(void* parameter);
        void writerLoop();
        void handleControl(const UsbV2::ControlRecord& record);
        bool enqueueRaw(const std::uint8_t* bytes,std::size_t length);
        bool enqueueControl(
            const std::uint8_t* bytes,std::size_t length,std::uint8_t kind,
            bool critical,bool txResultReservation = false,
            std::uint32_t resultCorrelationId = 0U);
        bool queueOutput(const EncodedRecord& record,bool control);
        void drainDeferredControl();
        bool writeRecord(const EncodedRecord& record);
        bool requeueReservedTxResult(const EncodedRecord& record);
        UsbV2::TxResponseReservation reserveTxResponse(
            std::uint32_t correlationId);
        bool markTxResponseQueued(std::uint32_t correlationId);
        void restoreTxResponsePending(std::uint32_t correlationId);
        void releaseTxResponse(std::uint32_t correlationId);
        bool txResponseCreditsFull() const;
        void reportParserDiagnostics();
        bool sendProtocolDiagnostic(
            UsbV2::ProtocolDiagnosticReason reason);
        bool makeHello();

        QueueHandle_t queue_ = nullptr;
        QueueHandle_t criticalQueue_ = nullptr;
        QueueHandle_t deferredControlQueue_ = nullptr;
        TaskHandle_t writerTask_ = nullptr;
        TxRequestHandler txHandler_ = nullptr;
        void* txContext_ = nullptr;
        UsbV2::ControlStreamParser controlParser_;
        UsbV2::TxAuthorization authorization_;
        UsbV2::BusClock clocks_;
        std::uint64_t hardwareId_ = 0U;
        UsbV2::ServiceBudget serviceBudget_;
        UsbV2::TxResponseCredits txResponseCredits_;
        UsbV2::TxRequestRateLimiter txRequestRateLimiter_;
        UsbV2::ParserStatistics parserReported_;
        std::uint32_t diagnosticSequence_ = 0U;
        std::uint32_t lastHelloAttemptMs_ = 0U;
        mutable portMUX_TYPE statsMux_ = portMUX_INITIALIZER_UNLOCKED;
        Statistics statistics_;
    };
}
