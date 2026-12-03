#pragma once

#include "can/can_frame.h"
#include "usb_protocol_v2.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace UsbV2
{
#ifndef CAN_USB_BAUD
#define CAN_USB_BAUD 1000000UL
#endif

// USB-B exposes CAN Mid/MCP bus 1 and TLE6255G/TWAI bus 2, both RX/TX.
class RawTransport
{
public:
    static constexpr std::uint32_t BAUD = CAN_USB_BAUD;

    struct Statistics
    {
        std::uint32_t rawDrops = 0U;
        std::uint32_t controlDrops = 0U;
        std::uint32_t controlDeferred = 0U;
        std::uint32_t criticalOverruns = 0U;
        std::uint32_t uartDrops = 0U;
        std::uint32_t currentQueueDepth = 0U;
        std::uint32_t maxQueueDepth = 0U;
        std::uint32_t writerMaxLatencyMs = 0U;
        std::uint32_t writerLateCount = 0U;
        std::uint32_t uartBytesWritten = 0U;
        std::uint32_t uartWriteAttempts = 0U;
        std::uint32_t uartWriteFailures = 0U;
        std::uint32_t queueHighWatermark = 0U;
        std::uint32_t txAccepted = 0U;
        std::uint32_t txRejected = 0U;
        std::uint32_t txResults = 0U;
        std::uint32_t txAdmissionBackpressure = 0U;
        std::uint32_t protocolDiagnostics = 0U;
        std::uint32_t unreservedTxResults = 0U;
        ParserStatistics parser;
    };

    using TxRequestHandler = void (*)(const Can::TxRequest&,void* context);

    bool begin(TxRequestHandler handler,void* context);
    void update();
    bool sendCanFrame(const Can::Frame& frame);
    bool sendHealth(
        const std::uint32_t* counters,std::size_t counterCount,
        std::uint32_t busOffEvents,std::uint32_t recoveries,
        std::uint8_t stateFlags,std::uint8_t bus = 1U);
    bool sendTxResult(
        TxResultCode code,std::uint8_t txBuffer,std::uint32_t correlationId,
        std::uint32_t canId,std::uint64_t timestampUs,std::uint8_t bus = 1U);
    bool sendLifecycle(
        std::uint8_t event,std::uint8_t stateFlags,std::uint32_t sequence,
        std::uint32_t reason,std::uint64_t timestampUs);
    std::uint64_t bootEpoch() const { return authorization_.bootEpoch; }
    std::uint64_t sessionToken() const { return authorization_.sessionToken; }
    Statistics statistics() const;
    static bool helloDue(std::uint32_t now,std::uint32_t last)
    { return static_cast<std::uint32_t>(now-last)>=5000U; }

private:
    static constexpr std::uint8_t CAN_MID_INTERNAL_BUS = 1U;
    static constexpr std::uint8_t CAN_MID_WIRE_BUS = 1U;
    static constexpr std::uint8_t SWCAN_INTERNAL_BUS = 2U;
    static constexpr std::uint8_t SWCAN_WIRE_BUS = 2U;

    struct EncodedRecord
    {
        std::uint8_t length = 0U;
        std::uint8_t kind = 0U;
        bool budgetCharged = false;
        bool txResultReservation = false;
        std::uint32_t resultCorrelationId = 0U;
        std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE> bytes{};
    };

    static void writerTaskEntry(void* parameter);
    void writerLoop();
    bool makeHello();
    void handleControl(const ControlRecord& record);
    bool enqueueRaw(const std::uint8_t* bytes,std::size_t length);
    bool enqueueControl(
        const std::uint8_t* bytes,std::size_t length,std::uint8_t kind,
        bool critical,bool txResultReservation = false,
        std::uint32_t resultCorrelationId = 0U);
    bool queueOutput(const EncodedRecord& record,bool control);
    void drainDeferredControl();
    bool writeRecord(const EncodedRecord& record);
    bool requeueReservedTxResult(const EncodedRecord& record);
    TxResponseReservation reserveTxResponse(std::uint32_t correlationId);
    bool markTxResponseQueued(std::uint32_t correlationId);
    void restoreTxResponsePending(std::uint32_t correlationId);
    void releaseTxResponse(std::uint32_t correlationId);
    bool txResponseCreditsFull() const;
    void reportParserDiagnostics();
    bool sendProtocolDiagnostic(ProtocolDiagnosticReason reason);

    QueueHandle_t queue_ = nullptr;
    QueueHandle_t criticalQueue_ = nullptr;
    QueueHandle_t deferredControlQueue_ = nullptr;
    TaskHandle_t writerTask_ = nullptr;
    TxRequestHandler txHandler_ = nullptr;
    void* txContext_ = nullptr;
    ControlStreamParser controlParser_;
    TxAuthorization authorization_;
    BusClock clock_;
    ServiceBudget serviceBudget_;
    TxResponseCredits txResponseCredits_;
    TxRequestRateLimiter txRequestRateLimiter_;
    ParserStatistics parserReported_;
    std::uint32_t diagnosticSequence_ = 0U;
    std::uint32_t lastHelloAttemptMs_ = 0U;
    std::uint64_t hardwareId_ = 0U;
    mutable portMUX_TYPE statsMux_ = portMUX_INITIALIZER_UNLOCKED;
    Statistics statistics_;
};
}
