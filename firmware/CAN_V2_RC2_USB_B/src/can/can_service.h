#pragma once

#include "arduino_mcp_transport.h"
#include "can_frame.h"
#include "mcp2515_driver.h"
#include "raw_queue_policy.h"
#include "tx_deduplicator.h"
#include "usb/usb_raw_transport.h"
#if !defined(CAN_USB_BINARY_ONLY) || !CAN_USB_BINARY_ONLY
#include "network/tcp_client.h"
#endif

#include <Arduino.h>
#include <SPI.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace Can
{
    struct BusConfiguration
    {
        bool active = false;
        std::uint8_t interruptPin = 0;
        std::uint8_t sckPin = 0;
        std::uint8_t mosiPin = 0;
        std::uint8_t misoPin = 0;
        std::uint8_t chipSelectPin = 0;
        std::uint32_t spiFrequencyHz = 0;
        std::uint32_t readbackIntervalFrames = 0;
        std::uint32_t crystalFrequencyHz = 0;
        std::uint32_t canSpeedHz = 0;
        bool listenOnly = true;
        const char* name = nullptr;
        const char* spiHost = nullptr;
        const char* obdPins = nullptr;
    };

    struct BusStatistics
    {
        bool initialized = false;
        bool modeMismatch = false;
        bool configurationMismatch = false;
        std::uint64_t received = 0;
        std::uint64_t lastFrameUs = 0;
        std::uint64_t lastHealthUs = 0;
        std::uint64_t lastTaskProgressUs = 0;
        std::uint64_t readerTaskIterations = 0;
        std::uint64_t readerActiveUs = 0;
        std::uint32_t lastSequence = 0;
        std::uint32_t initAttempts = 0;
        std::uint32_t initSuccesses = 0;
        std::uint32_t initFailures = 0;
        std::uint32_t recoveries = 0;
        std::uint32_t lifecycleEvents = 0;
        std::uint32_t readErrors = 0;
        std::uint32_t spiErrors = 0;
        std::uint32_t spiReadbackMismatches = 0;
        std::uint32_t invalidFrames = 0;
        std::uint32_t mutexTimeouts = 0;
        std::uint32_t txRejected = 0;
        std::uint32_t txErrors = 0;
        std::uint32_t rxOverflowEvents = 0;
        std::uint32_t rx0OverflowEvents = 0;
        std::uint32_t rx1OverflowEvents = 0;
        std::uint32_t errorWarningEvents = 0;
        std::uint32_t errorPassiveEvents = 0;
        std::uint32_t busOffEvents = 0;
        std::uint32_t modeMismatchEvents = 0;
        std::uint32_t configurationMismatchEvents = 0;
        std::uint32_t transientHealthMismatchEvents = 0;
        std::uint32_t healthSpiFailures = 0;
        std::uint32_t healthAllOnesFailures = 0;
        std::uint32_t healthAllZeroFailures = 0;
        std::uint32_t healthSamples = 0;
        std::uint32_t healthSliceDeferrals = 0;
        std::uint32_t maxReadBurst = 0;
        std::uint32_t lastReadBurst = 0;
        std::uint64_t maxRxCriticalUs = 0;
        std::uint64_t maxPostRxUs = 0;
        std::uint32_t interruptDispatchSamples = 0;
        std::uint32_t maxInterruptDispatchUs = 0;
        std::uint64_t maxHealthSliceUs = 0;
        std::uint64_t maxHealthSnapshotUs = 0;
        std::uint32_t intFallingEdges = 0;
        std::uint32_t intRisingEdges = 0;
        std::uint64_t intNotifications = 0;
        std::uint64_t intNotificationWakeups = 0;
        std::uint32_t intUnexpectedHighEvents = 0;
        std::uint32_t intStuckLowEvents = 0;
        std::uint64_t intLastChangeUs = 0;
        std::uint64_t intLowSinceUs = 0;
        std::uint8_t intState = HIGH;
        Mcp2515Health health;
        Mcp2515Health lastTransientHealth;
        Mcp2515InitReport initReport;
        Mcp2515ReadDiagnostics lastReadFailure;
        Mcp2515DriverStatistics driverStatistics;
    };

    struct RawPipelineStatistics
    {
        std::uint32_t queueDepth = 0;
        std::uint32_t queueHighWatermark = 0;
        std::uint32_t queueDroppedOldest = 0;
        std::uint32_t enqueueFailures = 0;
        std::uint32_t sendFailures = 0;
        std::uint32_t staleFrames = 0;
    };

    typedef void (*FrameObserver)(const Frame& frame);

    class Service
    {
    public:
        typedef void (*InternalTxCompletion)(const TxOutcome& outcome);

#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
        explicit Service(UsbV2::RawTransport& usbTransport);
#else
        explicit Service(Network::TcpClient& tcpClient);
#endif

        // Отказ одного MCP не запрещает работу второго, Wi-Fi и OTA.
        bool begin(FrameObserver observer = nullptr);
        void releaseReaders();
        // Only the passive TWAI receiver calls this method. Bus 2 never
        // enters the MCP2515 TX path or the shared active-bus ABI.
        bool submitSwcanRaw(const Frame& frame);
        void submitCoreTx(const TxRequest& request);
        // Non-blocking internal producer.  The sole MCP2515 writer remains
        // txLoop(), so periodic diagnostics never touch the controller from
        // a timer/service task.
        bool submitInternalTx(
            const Frame& frame,InternalTxCompletion completion);
        TxOutcome transmit(const Frame& frame);
        bool configureBus(
            std::uint8_t bus,bool enabled,std::uint32_t speedHz,bool listenOnly);

        BusStatistics statistics(std::uint8_t bus) const;
        BusConfiguration configuration(std::uint8_t bus) const;
        bool busEnabled(std::uint8_t bus) const;
        bool busListenOnly(std::uint8_t bus) const;
        bool transmitLocked() const;
        bool started() const;
        bool degraded() const;
        std::uint32_t busSpeed(std::uint8_t bus) const;
        std::uint32_t droppedRawFrames() const;
        std::uint32_t staleRawFrames() const;
        std::uint32_t rawQueueHighWatermark() const;
        RawPipelineStatistics rawPipelineStatistics() const;
        std::uint32_t readerStackHighWaterBytes(std::uint8_t bus) const;
        std::uint32_t rawTaskStackHighWaterBytes() const;
        std::uint32_t txTaskStackHighWaterBytes() const;
        std::uint32_t summaryTaskStackHighWaterBytes() const;

    private:
        struct ReaderContext
        {
            Service* service = nullptr;
            std::uint8_t bus = 0;
        };

        struct QueuedTx
        {
            enum class Kind : std::uint8_t
            {
                CORE,
                SYNCHRONOUS,
                INTERNAL
            };

            Kind kind = Kind::CORE;
            TxRequest request;
            std::uint32_t synchronousToken = 0;
            InternalTxCompletion internalCompletion = nullptr;
        };

        bool initializeBus(
            std::uint8_t bus,
            bool retry,
            bool emitLifecycle = true,
            bool emitStatusLog = true);
        void readerLoop(std::uint8_t bus);
        void rawLoop();
        void txLoop();
        void summaryLoop();
        bool tryReadHealthSlice(
            std::uint8_t bus,
            Mcp2515Driver& current,
            Mcp2515HealthSlice slice,
            Mcp2515Health& health,
            Mcp2515DriverStatistics& driverStatistics,
            bool allowAssertedInterrupt);
        void publishHealth(
            std::uint8_t bus,
            const Mcp2515Health& firstHealth,
            const Mcp2515Health* confirmation,
            const Mcp2515DriverStatistics& driverStatistics,
            std::uint64_t snapshotDurationUs);
        void updateIntState(
            std::uint8_t bus,std::uint8_t state,std::uint64_t nowUs);
        void recordReadFailure(
            std::uint8_t bus,ReadResult result,
            const Mcp2515ReadDiagnostics& diagnostics);
        bool queueRaw(const Frame& frame);
        std::uint32_t rawQueueDepth() const;
        void sendTxResult(
            const TxRequest& request,const TxOutcome& outcome);
        bool sendLifecycle(
            std::uint8_t bus,
            CorsaCanProtocol::BusLifecycleEvent event,
            std::uint32_t reason);
        TxOutcome executeTransmit(const Frame& frame);
        void accountTxOutcome(std::uint8_t bus,const TxOutcome& outcome);
        Mcp2515Driver* driver(std::uint8_t bus);

        static void IRAM_ATTR interruptEntry(void* parameter);
        static void readerTaskEntry(void* parameter);
        static void rawTaskEntry(void* parameter);
        static void txTaskEntry(void* parameter);
        static void summaryTaskEntry(void* parameter);

#if !defined(CAN_USB_BINARY_ONLY) || !CAN_USB_BINARY_ONLY
        Network::TcpClient& tcpClient_;
#endif
        UsbV2::RawTransport& usbTransport_;
        SPIClass spi0_;
        SPIClass spi1_;
        ArduinoMcpTransport transport0_;
        ArduinoMcpTransport transport1_;
        Mcp2515Driver driver0_;
        Mcp2515Driver driver1_;
        std::array<SemaphoreHandle_t,CorsaCanProtocol::MAX_BUS_COUNT> mutexes_{};
        std::array<TaskHandle_t,CorsaCanProtocol::MAX_BUS_COUNT> readerTasks_{};
        std::array<ReaderContext,CorsaCanProtocol::MAX_BUS_COUNT> readerContexts_{};
        std::array<volatile std::uint32_t,CorsaCanProtocol::MAX_BUS_COUNT>
            readerInterruptMicros_{};
        std::array<volatile std::uint32_t,CorsaCanProtocol::MAX_BUS_COUNT>
            readerInterruptSequences_{};
        std::array<volatile std::uint8_t,CorsaCanProtocol::MAX_BUS_COUNT>
            readerInterruptCores_{};
        std::array<std::uint32_t,CorsaCanProtocol::MAX_BUS_COUNT> sequences_{};
        std::array<BusStatistics,CorsaCanProtocol::MAX_BUS_COUNT> stats_{};
        std::array<BusConfiguration,CorsaCanProtocol::MAX_BUS_COUNT>
            runtimeConfig_{};
        std::array<bool,CorsaCanProtocol::MAX_BUS_COUNT> desiredEnabled_{
            {true,true,false}};
        std::array<std::uint32_t,CorsaCanProtocol::MAX_BUS_COUNT>
            lifecycleSequences_{};
        TxDeduplicator<64> txDeduplicator_;
        // Two isolated rings replace the former shared 256-entry queue
        // without increasing the total steady-state frame storage.
        static constexpr std::size_t RAW_RING_LENGTH = 128;
        std::array<
            Detail::SpscRing<Frame,RAW_RING_LENGTH>,
            (Swcan::ENABLED ? CorsaCanProtocol::MAX_BUS_COUNT :
                              CorsaCanProtocol::ACTIVE_BUS_COUNT)> rawRings_{};
        QueueHandle_t txQueue_ = nullptr;
        SemaphoreHandle_t synchronousTxMutex_ = nullptr;
        TaskHandle_t rawTask_ = nullptr;
        TaskHandle_t txTask_ = nullptr;
        TaskHandle_t summaryTask_ = nullptr;
        FrameObserver observer_ = nullptr;
        mutable portMUX_TYPE statsMux_ = portMUX_INITIALIZER_UNLOCKED;
        std::uint32_t rawQueueDroppedOldest_ = 0;
        std::uint32_t rawEnqueueFailures_ = 0;
        std::uint32_t rawSendFailures_ = 0;
        std::uint32_t staleRawFrames_ = 0;
        std::uint32_t rawQueueHighWatermark_ = 0;
        std::uint32_t synchronousToken_ = 0;
        std::uint32_t activeSynchronousToken_ = 0;
        TaskHandle_t synchronousWaiter_ = nullptr;
        TxOutcome synchronousOutcome_;
        std::atomic<bool> started_{false};
        std::atomic<bool> degraded_{false};
        std::atomic<bool> readersReleased_{false};
    };
}
