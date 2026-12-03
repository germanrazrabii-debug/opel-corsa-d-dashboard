#include "can_service.h"

#include "can_health_policy.h"
#include "lifecycle_publication_gate.h"
#include "raw_queue_policy.h"
#include "reader_scheduling_policy.h"
#include "pipeline_task_priorities.h"
#include "protocol/can_wire.h"
#include "telemetry/ids.h"

#include <driver/gpio.h>
#include <esp_timer.h>

#include "usb/binary_log_silencer.h"

#include <algorithm>
#include <array>

namespace
{
#ifndef CAN_RELEASE_SPI_FREQUENCY_HZ
#define CAN_RELEASE_SPI_FREQUENCY_HZ 4000000UL
#endif
#ifndef CAN_RELEASE_READBACK_INTERVAL_FRAMES
#define CAN_RELEASE_READBACK_INTERVAL_FRAMES 1024UL
#endif
#ifndef CAN_RELEASE_CAN0_READER_TASK_CORE
#define CAN_RELEASE_CAN0_READER_TASK_CORE 1
#endif
#ifndef CAN_RELEASE_CAN1_READER_TASK_CORE
#define CAN_RELEASE_CAN1_READER_TASK_CORE 1
#endif
#ifndef CAN_RELEASE_CAN1_READER_TASK_PRIORITY
#define CAN_RELEASE_CAN1_READER_TASK_PRIORITY 24
#endif
#ifndef CAN_RELEASE_DEFAULT_LISTEN_ONLY
#define CAN_RELEASE_DEFAULT_LISTEN_ONLY 0
#endif
#ifndef CAN_RELEASE_TX_LOCK
#define CAN_RELEASE_TX_LOCK 0
#endif

    constexpr std::uint32_t MCP_CRYSTAL_FREQUENCY_HZ = 8000000;
    constexpr std::uint32_t SPI_FREQUENCY_HZ =
        CAN_RELEASE_SPI_FREQUENCY_HZ;
    constexpr std::uint32_t READBACK_INTERVAL_FRAMES =
        CAN_RELEASE_READBACK_INTERVAL_FRAMES;
    constexpr BaseType_t CAN0_READER_TASK_CORE =
        CAN_RELEASE_CAN0_READER_TASK_CORE;
    constexpr BaseType_t CAN1_READER_TASK_CORE =
        CAN_RELEASE_CAN1_READER_TASK_CORE;
    constexpr BaseType_t PIPELINE_TASK_CORE = 0;
    // Protect the MCP2515 two-frame hardware buffers first. The RAW producer
    // runs only after the IRQ-driven readers have drained the controllers;
    // TCP then outranks RAW so the software queues cannot grow unchecked.
    constexpr UBaseType_t RAW_TASK_PRIORITY =
        static_cast<UBaseType_t>(PipelineTaskPriorities::RAW_PRODUCER);
    // Очереди должны покрывать короткий scheduling jitter, но не поглощать
    // весь internal heap: сетевой стек и OTA требуют собственного запаса RAM.
    // При RAW_MAX_AGE_US=250 ms глубина 256 уже покрывает примерно четверть
    // секунды потока около 1000 кадров/с; более старые кадры всё равно stale.
    constexpr std::size_t TX_QUEUE_LENGTH = 64;
    constexpr std::uint64_t RAW_MAX_AGE_US = 250000;
    constexpr std::size_t MAX_READS_PER_WAKE = 32;
    constexpr std::uint64_t HEALTH_INTERVAL_US = 1000000;
    // A complete MCP health snapshot used to run all six SPI slices in one
    // short idle window. Vehicle captures showed every sequence gap inside
    // those windows. Keep the overflow check first, then isolate each
    // remaining slice so the reader spends the intervening time exclusively
    // draining RXB0/RXB1. Six slices still complete in about one second.
    constexpr std::uint64_t HEALTH_SLICE_SPACING_US = 200000;
    // CAN0 has no 10 ms gap while the engine stream is dense, so its static
    // configuration scan waits instead of competing with live RX. Dynamic
    // MCP error states assert INT through ERRIE and bypass this quiet guard.
    constexpr std::uint64_t HEALTH_IDLE_GUARD_US = 10000;
    constexpr std::uint64_t HOT_STATISTICS_FLUSH_INTERVAL_US = 10000000;
    constexpr std::uint64_t INIT_RETRY_INTERVAL_US = 5000000;
    constexpr std::uint64_t INT_STUCK_INTERVAL_US = 100000;
    constexpr std::uint32_t SUMMARY_INTERVAL_MS = 10000;
    constexpr BaseType_t SUMMARY_TASK_CORE = 0;
    constexpr UBaseType_t SUMMARY_TASK_PRIORITY = 1;
    constexpr bool DEFAULT_LISTEN_ONLY =
        CAN_RELEASE_DEFAULT_LISTEN_ONLY != 0;
    constexpr bool TRANSMIT_SAFETY_LOCK = CAN_RELEASE_TX_LOCK != 0;
    // Give both readers the maximum application priority and isolate their
    // SPI critical paths on different cores. CAN1 only occupies a small duty
    // cycle, so preempting Core 0 briefly is preferable to losing a frame.
    constexpr UBaseType_t CAN0_READER_TASK_PRIORITY =
        configMAX_PRIORITIES - 1U;
    constexpr UBaseType_t CAN1_READER_TASK_PRIORITY =
        CAN_RELEASE_CAN1_READER_TASK_PRIORITY;
    // USB-B's sole admitted MCP2515 (CAN Mid, bus 1).
    constexpr int USB_B_CAN_MID_INT_GPIO = 32;
    constexpr int USB_B_CAN_MID_SCK_GPIO = 33;
    constexpr int USB_B_CAN_MID_MOSI_GPIO = 25;
    constexpr int USB_B_CAN_MID_MISO_GPIO = 26;
    constexpr int USB_B_CAN_MID_CS_GPIO = 27;

    constexpr bool usbBinaryOnly =
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
        true;
#else
        false;
#endif

    constexpr bool profileBusEnabled(std::uint8_t bus)
    {
        return usbBinaryOnly ? bus == 1U : bus < CorsaCanProtocol::ACTIVE_BUS_COUNT;
    }

    static_assert(
        SPI_FREQUENCY_HZ == 2000000U ||
        SPI_FREQUENCY_HZ == 4000000U ||
        SPI_FREQUENCY_HZ == 8000000U ||
        SPI_FREQUENCY_HZ == 10000000U,
        "CAN release SPI profile must be 2, 4, 8 or 10 MHz");
    static_assert(
        CAN0_READER_TASK_CORE == 0 || CAN0_READER_TASK_CORE == 1,
        "CAN0 reader task core must be 0 or 1");
    static_assert(
        CAN1_READER_TASK_CORE == 0 || CAN1_READER_TASK_CORE == 1,
        "CAN1 reader task core must be 0 or 1");
    static_assert(
        CAN0_READER_TASK_PRIORITY > 0 &&
        CAN0_READER_TASK_PRIORITY < configMAX_PRIORITIES,
        "CAN0 reader priority is outside the FreeRTOS range");
    static_assert(
        CAN1_READER_TASK_PRIORITY > 0 &&
        CAN1_READER_TASK_PRIORITY < configMAX_PRIORITIES,
        "CAN1 reader priority is outside the FreeRTOS range");
    static_assert(
        RAW_TASK_PRIORITY < configMAX_PRIORITIES,
        "CAN RAW consumer priority exceeds the FreeRTOS range");
    static_assert(
        sizeof(Can::Frame) <= 64,
        "CAN Frame became too large for bounded release queues");
    static_assert(
        USB_B_CAN_MID_INT_GPIO == 32 && USB_B_CAN_MID_SCK_GPIO == 33 &&
        USB_B_CAN_MID_MOSI_GPIO == 25 && USB_B_CAN_MID_MISO_GPIO == 26 &&
        USB_B_CAN_MID_CS_GPIO == 27,
        "USB-B CAN Mid MCP2515 pinout is owner-fixed");

    const Can::BusConfiguration BUS_CONFIG[CorsaCanProtocol::MAX_BUS_COUNT] =
    {
        {!usbBinaryOnly,19,18,5,17,16,SPI_FREQUENCY_HZ,READBACK_INTERVAL_FRAMES,
         MCP_CRYSTAL_FREQUENCY_HZ,500000,DEFAULT_LISTEN_ONLY,
         "POWERTRAIN","VSPI","6/14"},
        // USB-B / CAN Mid: owner-confirmed MCP2515 wiring.
        {true,USB_B_CAN_MID_INT_GPIO,USB_B_CAN_MID_SCK_GPIO,
         USB_B_CAN_MID_MOSI_GPIO,USB_B_CAN_MID_MISO_GPIO,
         USB_B_CAN_MID_CS_GPIO,SPI_FREQUENCY_HZ,READBACK_INTERVAL_FRAMES,
         MCP_CRYSTAL_FREQUENCY_HZ,95238,DEFAULT_LISTEN_ONLY,
         "BODY","HSPI","3/11"},
        {false,0,0,0,0,0,0,0,0,0,true,"RESERVED","NONE","1"}
    };

}

#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
Can::Service::Service(UsbV2::RawTransport& usbTransport)
    : usbTransport_(usbTransport),
      spi0_(VSPI),
#else
Can::Service::Service(Network::TcpClient& tcpClient)
    : tcpClient_(tcpClient),
      spi0_(VSPI),
#endif
      spi1_(HSPI),
      transport0_(spi0_,BUS_CONFIG[0].chipSelectPin,SPI_FREQUENCY_HZ),
      transport1_(spi1_,BUS_CONFIG[1].chipSelectPin,SPI_FREQUENCY_HZ),
      driver0_(transport0_,BUS_CONFIG[0].readbackIntervalFrames),
      driver1_(transport1_,BUS_CONFIG[1].readbackIntervalFrames)
{
    for (std::size_t index = 0;
         index < CorsaCanProtocol::MAX_BUS_COUNT;
         ++index)
    {
        runtimeConfig_[index] = BUS_CONFIG[index];
        readerInterruptCores_[index] = 0xFFU;
    }
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    // USB-B has no MCP2515 powertrain participant: it must never ACK bus 0.
    desiredEnabled_[0] = false;
#endif
}

bool Can::Service::begin(FrameObserver observer)
{
    readersReleased_.store(false,std::memory_order_release);
    observer_ = observer;
    txQueue_ = xQueueCreate(TX_QUEUE_LENGTH,sizeof(QueuedTx));
    synchronousTxMutex_ = xSemaphoreCreateMutex();
    if (txQueue_ == nullptr || synchronousTxMutex_ == nullptr)
    {
        Serial.println("[CAN] Не удалось создать raw/TX очереди/mutex");
        if (txQueue_ != nullptr)vQueueDelete(txQueue_);
        if (synchronousTxMutex_ != nullptr)
            vSemaphoreDelete(synchronousTxMutex_);
        txQueue_ = nullptr;
        synchronousTxMutex_ = nullptr;
        started_.store(false);
        degraded_.store(true);
        return false;
    }

    if (BUS_CONFIG[0].active)
        transport0_.begin(
            BUS_CONFIG[0].sckPin,BUS_CONFIG[0].misoPin,BUS_CONFIG[0].mosiPin);
    transport1_.begin(
        BUS_CONFIG[1].sckPin,BUS_CONFIG[1].misoPin,BUS_CONFIG[1].mosiPin);

    bool allReady = true;
    for (std::uint8_t bus = 0;
         bus < CorsaCanProtocol::ACTIVE_BUS_COUNT;
         ++bus)
    {
        if (!profileBusEnabled(bus))continue;
        mutexes_[bus] = xSemaphoreCreateMutex();
        pinMode(BUS_CONFIG[bus].interruptPin,INPUT_PULLUP);
        const std::uint64_t nowUs =
            static_cast<std::uint64_t>(esp_timer_get_time());

        portENTER_CRITICAL(&statsMux_);
        stats_[bus].intState = static_cast<std::uint8_t>(
            digitalRead(BUS_CONFIG[bus].interruptPin));
        stats_[bus].intLastChangeUs = nowUs;
        if (stats_[bus].intState == LOW)stats_[bus].intLowSinceUs = nowUs;
        portEXIT_CRITICAL(&statsMux_);

        if (mutexes_[bus] == nullptr || !initializeBus(bus,false))
            allReady = false;
    }

    // Essential task creation happens before reader IRQ attachment. This
    // common rollback therefore leaves neither orphan tasks/queues nor an
    // initialized controller silently participating in CAN ACK.
    const auto cleanupEssentialFailure = [this]()
    {
#if !defined(CAN_USB_BINARY_ONLY) || !CAN_USB_BINARY_ONLY
        if (summaryTask_ != nullptr)vTaskDelete(summaryTask_);
        if (rawTask_ != nullptr)vTaskDelete(rawTask_);
#endif
        if (txTask_ != nullptr)vTaskDelete(txTask_);
        summaryTask_ = nullptr;
        rawTask_ = nullptr;
        txTask_ = nullptr;

        for (std::uint8_t bus = 0;
             bus < CorsaCanProtocol::ACTIVE_BUS_COUNT;
             ++bus)
        {
            if (!profileBusEnabled(bus))continue;
            Mcp2515Driver* current = driver(bus);
            if (current != nullptr)current->disable();
            if (mutexes_[bus] != nullptr)
                vSemaphoreDelete(mutexes_[bus]);
            mutexes_[bus] = nullptr;
            portENTER_CRITICAL(&statsMux_);
            stats_[bus].initialized = false;
            portEXIT_CRITICAL(&statsMux_);
        }

        if (txQueue_ != nullptr)vQueueDelete(txQueue_);
        if (synchronousTxMutex_ != nullptr)
            vSemaphoreDelete(synchronousTxMutex_);
        txQueue_ = nullptr;
        synchronousTxMutex_ = nullptr;
        started_.store(false);
        degraded_.store(true);
    };

    const BaseType_t txResult = xTaskCreatePinnedToCore(
        txTaskEntry,"can-tx",6144,this,4,&txTask_,0);
#if !defined(CAN_USB_BINARY_ONLY) || !CAN_USB_BINARY_ONLY
    const BaseType_t rawResult = xTaskCreatePinnedToCore(
        rawTaskEntry,
        "can-to-core",
        8192,
        this,
        RAW_TASK_PRIORITY,
        &rawTask_,
        PIPELINE_TASK_CORE);
    if (rawResult != pdPASS || txResult != pdPASS)
    {
        Serial.println("[CAN] Не удалось запустить raw/TX задачи");
        cleanupEssentialFailure();
        return false;
    }

    const BaseType_t summaryResult = xTaskCreatePinnedToCore(
        summaryTaskEntry,
        "can-summary",
        4096,
        this,
        SUMMARY_TASK_PRIORITY,
        &summaryTask_,
        SUMMARY_TASK_CORE);
    if (summaryResult != pdPASS)
    {
        Serial.println(
            "[CAN] summary task creation failed; CAN disabled");
        cleanupEssentialFailure();
        return false;
    }
#else
    if (txResult != pdPASS)
    {
        Serial.println("[CAN] USB TX task creation failed; CAN disabled");
        cleanupEssentialFailure();
        return false;
    }
#endif

    bool anyReader = false;
    for (std::uint8_t bus = 0;
         bus < CorsaCanProtocol::ACTIVE_BUS_COUNT;
         ++bus)
    {
        if (!profileBusEnabled(bus))continue;
        if (mutexes_[bus] == nullptr)continue;
        readerContexts_[bus].service = this;
        readerContexts_[bus].bus = bus;
        const BaseType_t result = xTaskCreatePinnedToCore(
            readerTaskEntry,
            bus == 0 ? "can-rx0" : "can-rx1",
            8192,
            &readerContexts_[bus],
            bus == 0U ? CAN0_READER_TASK_PRIORITY :
                        CAN1_READER_TASK_PRIORITY,
            &readerTasks_[bus],
            bus == 0U ? CAN0_READER_TASK_CORE :
                        CAN1_READER_TASK_CORE);
        if (result != pdPASS)
        {
            allReady = false;
            degraded_.store(true);
            Mcp2515Driver* current = driver(bus);
            if (current != nullptr)current->disable();
            vSemaphoreDelete(mutexes_[bus]);
            mutexes_[bus] = nullptr;
            portENTER_CRITICAL(&statsMux_);
            stats_[bus].initialized = false;
            portEXIT_CRITICAL(&statsMux_);
            continue;
        }
        const gpio_num_t interruptPin = static_cast<gpio_num_t>(
            BUS_CONFIG[bus].interruptPin);
        esp_err_t interruptResult = gpio_set_intr_type(
            interruptPin,GPIO_INTR_NEGEDGE);
        if (interruptResult == ESP_OK)
        {
            interruptResult = gpio_isr_handler_add(
                interruptPin,interruptEntry,&readerContexts_[bus]);
        }
        if (interruptResult != ESP_OK)
        {
            Serial.printf(
                "[CAN%u] GPIO ISR attach failed error=%d; bus disabled\n",
                static_cast<unsigned>(bus),
                static_cast<int>(interruptResult));
            vTaskDelete(readerTasks_[bus]);
            readerTasks_[bus] = nullptr;
            allReady = false;
            degraded_.store(true);
            Mcp2515Driver* current = driver(bus);
            if (current != nullptr)current->disable();
            vSemaphoreDelete(mutexes_[bus]);
            mutexes_[bus] = nullptr;
            portENTER_CRITICAL(&statsMux_);
            stats_[bus].initialized = false;
            portEXIT_CRITICAL(&statsMux_);
        }
        else anyReader = true;
    }

    if (!anyReader)
    {
        Serial.println("[CAN] no reader task started; CAN disabled");
        cleanupEssentialFailure();
        return false;
    }

    started_.store(true);
    if (!allReady)degraded_.store(true);

    Serial.printf(
        "[CAN] release RX: SPI=%lu Hz readback=1/%lu burst=%u "
        "reader_core=%d/%d reader_prio=%u/%u raw_prio=%u "
        "can0_dedicated_poll=1 fast_rx=READ_RX_BUFFER "
        "raw_queue=%u age=%lu us\n",
        static_cast<unsigned long>(SPI_FREQUENCY_HZ),
        static_cast<unsigned long>(READBACK_INTERVAL_FRAMES),
        static_cast<unsigned>(MAX_READS_PER_WAKE),
        static_cast<int>(CAN0_READER_TASK_CORE),
        static_cast<int>(CAN1_READER_TASK_CORE),
        static_cast<unsigned>(CAN0_READER_TASK_PRIORITY),
        static_cast<unsigned>(CAN1_READER_TASK_PRIORITY),
        static_cast<unsigned>(RAW_TASK_PRIORITY),
        static_cast<unsigned>(
            Detail::SpscRing<Frame,RAW_RING_LENGTH>::usableCapacity()),
        static_cast<unsigned long>(RAW_MAX_AGE_US));
    Serial.printf(
        "[CAN] profile=%s tx_lock=%u CAN0=%s CAN1=%s degraded=%u\n",
        DEFAULT_LISTEN_ONLY ? "EMERGENCY_LISTEN_ONLY" : "NORMAL_READ_WRITE",
        TRANSMIT_SAFETY_LOCK ? 1U : 0U,
        runtimeConfig_[0].listenOnly ? "LISTEN_ONLY" : "NORMAL",
        runtimeConfig_[1].listenOnly ? "LISTEN_ONLY" : "NORMAL",
        degraded_.load() ? 1U : 0U);
    return started_.load();
}

void Can::Service::releaseReaders()
{
    // The controllers were initialized before setup finished creating the
    // diagnostics/network services. Reset them once more while both readers
    // are still behind the barrier, slow CAN1 first and high-rate CAN0 last,
    // then release both tasks into a clean RX epoch.
    for (int bus =
             static_cast<int>(CorsaCanProtocol::ACTIVE_BUS_COUNT) - 1;
         bus >= 0;
         --bus)
    {
        if (!profileBusEnabled(static_cast<std::uint8_t>(bus)))continue;
        if (mutexes_[static_cast<std::size_t>(bus)] != nullptr &&
            !initializeBus(
                static_cast<std::uint8_t>(bus),false,false,false))
            degraded_.store(true);
    }
    readersReleased_.store(true,std::memory_order_release);
    for (TaskHandle_t task : readerTasks_)
    {
        if (task != nullptr)xTaskNotifyGive(task);
    }
}

bool Can::Service::initializeBus(
    std::uint8_t bus,
    bool retry,
    bool emitLifecycle,
    bool emitStatusLog)
{
    if (bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT)
        return false;

    BusConfiguration config;
    bool desiredEnabled = false;
    portENTER_CRITICAL(&statsMux_);
    config = runtimeConfig_[bus];
    desiredEnabled = desiredEnabled_[bus];
    portEXIT_CRITICAL(&statsMux_);
    if (!config.active || !desiredEnabled)return false;

    Mcp2515Driver* current = driver(bus);
    if (current == nullptr || mutexes_[bus] == nullptr)return false;

    bool previouslyInitialized = false;
    bool hadFailures = false;
    std::uint32_t attempt = 0;
    portENTER_CRITICAL(&statsMux_);
    previouslyInitialized = stats_[bus].initSuccesses != 0;
    hadFailures = stats_[bus].initFailures != 0;
    attempt = ++stats_[bus].initAttempts;
    portEXIT_CRITICAL(&statsMux_);

    if (xSemaphoreTake(mutexes_[bus],pdMS_TO_TICKS(250)) != pdTRUE)
    {
        portENTER_CRITICAL(&statsMux_);
        ++stats_[bus].mutexTimeouts;
        ++stats_[bus].initFailures;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }

    const bool result = current->configure(
        config.canSpeedHz,config.listenOnly);
    const Mcp2515InitReport report = current->lastInitReport();
    const Mcp2515DriverStatistics driverStatistics =
        current->driverStatistics();
    xSemaphoreGive(mutexes_[bus]);

    portENTER_CRITICAL(&statsMux_);
    stats_[bus].initialized = result;
    stats_[bus].initReport = report;
    stats_[bus].driverStatistics = driverStatistics;
    stats_[bus].health = report.finalHealth;
    if (result)
    {
        ++stats_[bus].initSuccesses;
        if (retry && (previouslyInitialized || hadFailures))
            ++stats_[bus].recoveries;
    }
    else
    {
        ++stats_[bus].initFailures;
    }
    portEXIT_CRITICAL(&statsMux_);

    if (result && emitStatusLog)
    {
        Serial.printf(
            "[CAN%u] READY %s %lu bit/s, OBD %s, %s, "
            "INT=%u CS=%u CNF=%02X/%02X/%02X mode=%02X\n",
            static_cast<unsigned>(bus),
            config.name,
            static_cast<unsigned long>(config.canSpeedHz),
            config.obdPins,
            config.spiHost,
            static_cast<unsigned>(config.interruptPin),
            static_cast<unsigned>(config.chipSelectPin),
            report.finalHealth.cnf1,
            report.finalHealth.cnf2,
            report.finalHealth.cnf3,
            report.finalHealth.canstat);
    }
    else if (attempt <= 2U || (attempt % 12U) == 0U)
    {
        Serial.printf(
            "[CAN%u] INIT FAILED attempt=%lu stage=%u failure=%u "
            "reg=%02X expected=%02X actual=%02X CANSTAT=%02X EFLG=%02X\n",
            static_cast<unsigned>(bus),
            static_cast<unsigned long>(attempt),
            static_cast<unsigned>(report.stage),
            static_cast<unsigned>(report.failure),
            report.failedRegister,
            report.expectedValue,
            report.actualValue,
            report.finalHealth.canstat,
            report.finalHealth.eflg);
    }
    if (emitLifecycle)
    {
        sendLifecycle(
            bus,
            result
                ? (retry
                    ? CorsaCanProtocol::BusLifecycleEvent::RECOVERED
                    : CorsaCanProtocol::BusLifecycleEvent::STARTED)
                : CorsaCanProtocol::BusLifecycleEvent::RECOVERY_FAILED,
            result ? 0U :
                static_cast<std::uint32_t>(report.failure));
    }
    return result;
}

void Can::Service::readerLoop(std::uint8_t bus)
{
    while (!readersReleased_.load(std::memory_order_acquire))
        ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(20));

    Mcp2515Driver* current = driver(bus);
    std::uint64_t lastHealthUs = 0;
    std::uint64_t lastInitAttemptUs = 0;
    bool intStuckReported = false;
    bool healthSnapshotActive = false;
    bool healthConfirmationActive = false;
    bool healthFaultPriority = false;
    std::uint8_t healthSliceIndex = 0;
    std::uint64_t nextHealthSliceUs = 0;
    std::uint64_t healthSnapshotStartedUs = 0;
    Mcp2515Health healthSnapshot;
    Mcp2515Health firstHealthSnapshot;
    Mcp2515DriverStatistics healthDriverStatistics;
    std::array<Frame,MAX_READS_PER_WAKE> receivedFrames{};
    std::uint32_t handledInterruptGeneration = 0;
    std::uint32_t pendingInterruptDispatchSamples = 0;
    std::uint32_t pendingMaxInterruptDispatchUs = 0;
    std::uint64_t pendingMaxPostRxUs = 0;
    std::uint64_t pendingReceived = 0;
    std::uint64_t pendingLastFrameUs = 0;
    std::uint32_t pendingLastSequence = 0;
    std::uint64_t pendingMaxRxCriticalUs = 0;
    std::uint32_t pendingRawQueueHighWatermark = 0;
    std::uint64_t pendingReaderTaskIterations = 0;
    std::uint64_t pendingReaderActiveUs = 0;
    std::uint32_t pendingLastReadBurst = 0;
    std::uint32_t pendingMaxReadBurst = 0;
    std::uint64_t pendingIntNotifications = 0;
    std::uint64_t pendingIntNotificationWakeups = 0;
    std::uint32_t pendingIntUnexpectedHighEvents = 0;
    std::uint64_t localLastFrameUs = 0;
    std::uint8_t localIntState = HIGH;
    std::uint64_t localIntLowSinceUs = 0;
    bool cachedDesiredEnabled = true;
    bool cachedInitialized = true;
    std::uint64_t lastControlRefreshUs = 0;
    std::uint64_t lastHotStatisticsFlushUs = 0;

    auto flushHotStatistics = [&](std::uint64_t progressUs)
    {
        if (pendingReaderTaskIterations == 0U &&
            pendingReceived == 0U &&
            pendingInterruptDispatchSamples == 0U &&
            pendingIntNotifications == 0U &&
            pendingIntUnexpectedHighEvents == 0U)
            return;

        portENTER_CRITICAL(&statsMux_);
        stats_[bus].received += pendingReceived;
        if (pendingReceived != 0U)
        {
            stats_[bus].lastFrameUs = pendingLastFrameUs;
            stats_[bus].lastSequence = pendingLastSequence;
        }
        stats_[bus].maxRxCriticalUs = std::max(
            stats_[bus].maxRxCriticalUs,pendingMaxRxCriticalUs);
        rawQueueHighWatermark_ = std::max(
            rawQueueHighWatermark_,pendingRawQueueHighWatermark);
        stats_[bus].readerTaskIterations += pendingReaderTaskIterations;
        stats_[bus].lastTaskProgressUs = progressUs;
        stats_[bus].readerActiveUs += pendingReaderActiveUs;
        stats_[bus].lastReadBurst = pendingLastReadBurst;
        stats_[bus].maxReadBurst = std::max(
            stats_[bus].maxReadBurst,pendingMaxReadBurst);
        stats_[bus].intNotifications += pendingIntNotifications;
        stats_[bus].intNotificationWakeups +=
            pendingIntNotificationWakeups;
        stats_[bus].intUnexpectedHighEvents +=
            pendingIntUnexpectedHighEvents;
        stats_[bus].interruptDispatchSamples +=
            pendingInterruptDispatchSamples;
        stats_[bus].maxInterruptDispatchUs = std::max(
            stats_[bus].maxInterruptDispatchUs,
            pendingMaxInterruptDispatchUs);
        stats_[bus].maxPostRxUs = std::max(
            stats_[bus].maxPostRxUs,pendingMaxPostRxUs);
        portEXIT_CRITICAL(&statsMux_);

        pendingReceived = 0;
        pendingLastFrameUs = 0;
        pendingLastSequence = 0;
        pendingMaxRxCriticalUs = 0;
        pendingRawQueueHighWatermark = 0;
        pendingReaderTaskIterations = 0;
        pendingReaderActiveUs = 0;
        pendingLastReadBurst = 0;
        pendingMaxReadBurst = 0;
        pendingIntNotifications = 0;
        pendingIntNotificationWakeups = 0;
        pendingIntUnexpectedHighEvents = 0;
        pendingInterruptDispatchSamples = 0;
        pendingMaxInterruptDispatchUs = 0;
        pendingMaxPostRxUs = 0;
    };

    for (;;)
    {
        const std::uint64_t iterationStartUs =
            static_cast<std::uint64_t>(esp_timer_get_time());

        if (current == nullptr)
        {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        std::uint8_t intState = static_cast<std::uint8_t>(
            digitalRead(BUS_CONFIG[bus].interruptPin));
        // Never wait for the cross-core statistics lock while MCP2515 INT is
        // asserted. Control state changes are rare and may tolerate a bounded
        // 10 ms refresh, while the two hardware RX buffers cannot.
        if (intState != LOW &&
            (lastControlRefreshUs == 0U ||
             iterationStartUs - lastControlRefreshUs >= 10000U))
        {
            portENTER_CRITICAL(&statsMux_);
            cachedDesiredEnabled = desiredEnabled_[bus];
            cachedInitialized = stats_[bus].initialized;
            portEXIT_CRITICAL(&statsMux_);
            lastControlRefreshUs = iterationStartUs;
        }
        if (!cachedDesiredEnabled)
        {
            healthSnapshotActive = false;
            healthConfirmationActive = false;
            flushHotStatistics(iterationStartUs);
            portENTER_CRITICAL(&statsMux_);
            ++stats_[bus].readerTaskIterations;
            stats_[bus].lastTaskProgressUs = iterationStartUs;
            portEXIT_CRITICAL(&statsMux_);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (!cachedInitialized)
        {
            healthSnapshotActive = false;
            healthConfirmationActive = false;
            flushHotStatistics(iterationStartUs);
            if (iterationStartUs - lastInitAttemptUs >=
                INIT_RETRY_INTERVAL_US)
            {
                lastInitAttemptUs = iterationStartUs;
                initializeBus(bus,true);
            }
            const std::uint64_t finishedUs =
                static_cast<std::uint64_t>(esp_timer_get_time());
            portENTER_CRITICAL(&statsMux_);
            ++stats_[bus].readerTaskIterations;
            stats_[bus].lastTaskProgressUs = finishedUs;
            stats_[bus].readerActiveUs += finishedUs - iterationStartUs;
            portEXIT_CRITICAL(&statsMux_);
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        if (bus == 0U && intState == LOW)
        {
            const std::uint32_t notifications =
                ulTaskNotifyTake(pdTRUE,0);
            pendingIntNotifications += notifications;
            if (notifications != 0U)++pendingIntNotificationWakeups;
        }
        const bool scheduledHealthDue = healthSnapshotActive
            ? iterationStartUs >= nextHealthSliceUs
            : iterationStartUs - lastHealthUs >= HEALTH_INTERVAL_US;
        const std::uint64_t idleAtIterationUs =
            localLastFrameUs == 0U || iterationStartUs < localLastFrameUs
                ? HEALTH_IDLE_GUARD_US
                : iterationStartUs - localLastFrameUs;
        const bool healthWorkDue = intState == LOW ||
            (scheduledHealthDue &&
             idleAtIterationUs >= HEALTH_IDLE_GUARD_US);
        if (bus == 0U && intState != LOW && !healthWorkDue)
        {
            // Core 1 is reserved for CAN0. Poll the physical INT level without
            // a tick-sized scheduler wait; health and control work still run
            // at their bounded intervals.
            if (iterationStartUs - lastHotStatisticsFlushUs >=
                HOT_STATISTICS_FLUSH_INTERVAL_US)
            {
                flushHotStatistics(iterationStartUs);
                lastHotStatisticsFlushUs = iterationStartUs;
            }
            continue;
        }
        if (bus != 0U && intState != LOW)
        {
            const std::uint32_t notifications =
                ulTaskNotifyTake(
                    pdTRUE,
                    pdMS_TO_TICKS(
                        Detail::readerNotificationWaitMilliseconds(
                            healthSnapshotActive)));
            if (notifications != 0)
            {
                pendingIntNotifications += notifications;
                ++pendingIntNotificationWakeups;
            }
        }

        const std::uint64_t workStartUs =
            static_cast<std::uint64_t>(esp_timer_get_time());
        const std::uint32_t interruptGeneration =
            readerInterruptSequences_[bus];
        if ((interruptGeneration & 1U) == 0U &&
            interruptGeneration != handledInterruptGeneration)
        {
            const std::uint32_t interruptMicros =
                readerInterruptMicros_[bus];
            const std::uint32_t dispatchNowUs =
                static_cast<std::uint32_t>(esp_timer_get_time());
            if (interruptGeneration == readerInterruptSequences_[bus])
            {
                const std::uint32_t dispatchUs =
                    dispatchNowUs - interruptMicros;
                ++pendingInterruptDispatchSamples;
                pendingMaxInterruptDispatchUs = std::max(
                    pendingMaxInterruptDispatchUs,dispatchUs);
                handledInterruptGeneration = interruptGeneration;
            }
        }
        std::uint32_t burst = 0;
        std::uint64_t rxCriticalFinishedUs = workStartUs;
        if (xSemaphoreTake(mutexes_[bus],pdMS_TO_TICKS(20)) != pdTRUE)
        {
            portENTER_CRITICAL(&statsMux_);
            ++stats_[bus].mutexTimeouts;
            ++stats_[bus].readErrors;
            portEXIT_CRITICAL(&statsMux_);
        }
        else
        {
            const std::uint64_t rxCriticalStartedUs =
                static_cast<std::uint64_t>(esp_timer_get_time());
            for (std::size_t readIndex = 0;
                 readIndex < MAX_READS_PER_WAKE;
                 ++readIndex)
            {
                Frame& frame = receivedFrames[burst];
                frame = Frame();
                const ReadResult result = current->readFrame(frame);
                const Mcp2515ReadDiagnostics readDiagnostics =
                    current->lastReadDiagnostics();

                if (result == ReadResult::NO_FRAME)break;
                if (result != ReadResult::FRAME_READY)
                {
                    // RX-флаг уже был установлен и буфер очищен драйвером.
                    // Резервируем sequence, чтобы Core увидел разрыв потока.
                    if (readDiagnostics.rxBuffer <= 1U)
                        ++sequences_[bus];
                    recordReadFailure(bus,result,readDiagnostics);
                    break;
                }

                frame.bus = bus;
                frame.timestampUs =
                    static_cast<std::uint64_t>(esp_timer_get_time());
                frame.sequence = sequences_[bus]++;
                ++burst;
                if (!Detail::readerShouldContinueDrain(
                        digitalRead(BUS_CONFIG[bus].interruptPin) == LOW,
                        burst,MAX_READS_PER_WAKE))
                    break;
            }
            rxCriticalFinishedUs =
                static_cast<std::uint64_t>(esp_timer_get_time());
            xSemaphoreGive(mutexes_[bus]);
            pendingMaxRxCriticalUs = std::max(
                pendingMaxRxCriticalUs,
                rxCriticalFinishedUs - rxCriticalStartedUs);
        }

        if (burst != 0)
        {
            const Frame& lastFrame = receivedFrames[burst - 1U];
            pendingReceived += burst;
            pendingLastFrameUs = lastFrame.timestampUs;
            pendingLastSequence = lastFrame.sequence;
            localLastFrameUs = lastFrame.timestampUs;

            // USB-B emits each MCP frame directly through observer_; its
            // legacy TCP raw producer is intentionally absent.
#if !defined(CAN_USB_BINARY_ONLY) || !CAN_USB_BINARY_ONLY
            // Сначала production raw, затем необязательные диагностические копии.
            bool rawQueued = false;
            for (std::size_t index = 0; index < burst; ++index)
            {
                rawQueued = queueRaw(receivedFrames[index]) || rawQueued;
                if (observer_ != nullptr)observer_(receivedFrames[index]);
            }
            (void)rawQueued;
            const std::uint32_t depth = rawQueueDepth();
            pendingRawQueueHighWatermark = std::max(
                pendingRawQueueHighWatermark,depth);
#else
            for (std::size_t index = 0; index < burst; ++index)
                if (observer_ != nullptr)observer_(receivedFrames[index]);
#endif
            const std::uint64_t postRxFinishedUs =
                static_cast<std::uint64_t>(esp_timer_get_time());
            pendingMaxPostRxUs = std::max(
                pendingMaxPostRxUs,
                postRxFinishedUs - rxCriticalFinishedUs);
        }

        const std::uint64_t nowUs =
            static_cast<std::uint64_t>(esp_timer_get_time());
        const std::uint8_t finalIntState = static_cast<std::uint8_t>(
            digitalRead(BUS_CONFIG[bus].interruptPin));
        if (intState != LOW && burst != 0)
            ++pendingIntUnexpectedHighEvents;

        // A successful receive pass must return to the MCP2515 immediately.
        // Health snapshots and stuck-INT diagnostics are idle-path work; doing
        // their stats copy and state machine for every live CAN frame consumes
        // the small three-buffer margin (RXB0, RXB1 and MAB) on CAN0 bursts.
        if (!Detail::readerNeedsIdleDiagnostics(burst))
        {
            const std::uint64_t finishedUs =
                static_cast<std::uint64_t>(esp_timer_get_time());
            ++pendingReaderTaskIterations;
            pendingReaderActiveUs += finishedUs - workStartUs;
            pendingLastReadBurst = burst;
            pendingMaxReadBurst = std::max(pendingMaxReadBurst,burst);
            continue;
        }

        if (localIntState != finalIntState)
        {
            localIntState = finalIntState;
            localIntLowSinceUs = finalIntState == LOW ? nowUs : 0U;
        }
        updateIntState(bus,finalIntState,nowUs);
        const std::uint64_t frameIdleUs =
            localLastFrameUs == 0U || nowUs < localLastFrameUs
                ? HEALTH_IDLE_GUARD_US
                : nowUs - localLastFrameUs;
        if (localIntState == LOW && localIntLowSinceUs != 0U &&
            nowUs >= localIntLowSinceUs &&
            nowUs - localIntLowSinceUs >= INT_STUCK_INTERVAL_US)
        {
            if (!intStuckReported)
            {
                portENTER_CRITICAL(&statsMux_);
                ++stats_[bus].intStuckLowEvents;
                portEXIT_CRITICAL(&statsMux_);
                intStuckReported = true;
            }
        }
        else if (localIntState != LOW)
        {
            intStuckReported = false;
        }

        const bool assertedFaultEligible =
            finalIntState == LOW && burst == 0U &&
            localIntLowSinceUs != 0U && nowUs >= localIntLowSinceUs &&
            nowUs - localIntLowSinceUs >= INT_STUCK_INTERVAL_US;
        if (Detail::readerShouldPrioritizeFault(assertedFaultEligible,
                healthSnapshotActive,healthFaultPriority,healthSliceIndex))
        {
            // A scheduled static scan must never delay EFLG after ERRIE has
            // asserted INT. Restart at the INTERRUPTS slice.
            healthSnapshotActive = false;
            healthConfirmationActive = false;
            healthFaultPriority = true;
            healthSliceIndex = 0;
            nextHealthSliceUs = 0;
        }
        if (!healthSnapshotActive &&
            (nowUs - lastHealthUs >= HEALTH_INTERVAL_US ||
             assertedFaultEligible))
        {
            lastHealthUs = nowUs;
            healthSnapshotActive = true;
            healthFaultPriority = assertedFaultEligible;
            healthConfirmationActive = false;
            healthSliceIndex = 0;
            healthSnapshot = Mcp2515Health();
            firstHealthSnapshot = Mcp2515Health();
            healthDriverStatistics = Mcp2515DriverStatistics();
            healthSnapshotStartedUs = nowUs;
            nextHealthSliceUs = nowUs;
        }

        if (healthSnapshotActive &&
            nowUs >= nextHealthSliceUs &&
            Detail::readerMaySampleHealth(
                finalIntState == LOW,
                burst,
                frameIdleUs,
                HEALTH_IDLE_GUARD_US))
        {
            const bool allowAssertedInterrupt = assertedFaultEligible;
            const Mcp2515HealthSlice slice =
                static_cast<Mcp2515HealthSlice>(healthSliceIndex);
            if (tryReadHealthSlice(
                    bus,*current,slice,healthSnapshot,
                    healthDriverStatistics,
                    allowAssertedInterrupt))
            {
                ++healthSliceIndex;
                nextHealthSliceUs =
                    static_cast<std::uint64_t>(esp_timer_get_time()) +
                    HEALTH_SLICE_SPACING_US;
                if (healthSliceIndex >= static_cast<std::uint8_t>(
                        Mcp2515HealthSlice::COUNT))
                {
                    const Mcp2515InitReport report =
                        statistics(bus).initReport;
                    const HealthClassification classification =
                        classifyHealth(healthSnapshot,report);
                    if (!healthConfirmationActive &&
                        classification.requiresRecovery)
                    {
                        firstHealthSnapshot = healthSnapshot;
                        healthSnapshot = Mcp2515Health();
                        healthSliceIndex = 0;
                        healthConfirmationActive = true;
                    }
                    else
                    {
                        const std::uint64_t completedUs =
                            static_cast<std::uint64_t>(esp_timer_get_time());
                        publishHealth(
                            bus,
                            healthConfirmationActive
                                ? firstHealthSnapshot
                                : healthSnapshot,
                            healthConfirmationActive
                                ? &healthSnapshot
                                : nullptr,
                            healthDriverStatistics,
                            completedUs - healthSnapshotStartedUs);
                        healthSnapshotActive = false;
                        healthConfirmationActive = false;
                        healthSliceIndex = 0;
                        nextHealthSliceUs = 0;
                    }
                }
            }
        }

        const std::uint64_t finishedUs =
            static_cast<std::uint64_t>(esp_timer_get_time());
        ++pendingReaderTaskIterations;
        pendingReaderActiveUs += finishedUs - workStartUs;
        pendingLastReadBurst = burst;
        pendingMaxReadBurst = std::max(pendingMaxReadBurst,burst);
        flushHotStatistics(finishedUs);

        if (Detail::readerPassMustBlock(
                finalIntState == LOW,burst,MAX_READS_PER_WAKE))
            vTaskDelay(pdMS_TO_TICKS(1));
        else
            taskYIELD();
    }
}

void Can::Service::summaryLoop()
{
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    // USB-only emits health via RawTransport in main.cpp.  This legacy TCP
    // lifecycle/Serial summary loop is deliberately absent from the image.
    vTaskDelete(nullptr);
#else
    // Serial output can block for several milliseconds at 115200 baud.
    // Never print from a time-critical MCP2515 reader: two hardware RX
    // buffers are not enough to cover that pause on the 500 kbit/s bus.
    std::array<BusStatistics,CorsaCanProtocol::ACTIVE_BUS_COUNT> previous{};
    std::array<bool,CorsaCanProtocol::ACTIVE_BUS_COUNT> observed{};
    std::uint32_t lastSummaryMs = millis();
    LifecyclePublicationGate<
        CorsaCanProtocol::ACTIVE_BUS_COUNT> lifecyclePublication;

    for (;;)
    {
        vTaskDelay(pdMS_TO_TICKS(100));
        const std::uint32_t nowMs = millis();
        const std::uint32_t generation =
            tcpClient_.connectionGeneration();
        for (std::uint8_t bus = 0;
             bus < CorsaCanProtocol::ACTIVE_BUS_COUNT;
             ++bus)
        {
            if (lifecyclePublication.needed(
                    bus,tcpClient_.isConnected(),generation))
            {
                const BusStatistics current = statistics(bus);
                bool desiredEnabled = false;
                portENTER_CRITICAL(&statsMux_);
                desiredEnabled = desiredEnabled_[bus];
                portEXIT_CRITICAL(&statsMux_);
                if (sendLifecycle(
                        bus,
                        !desiredEnabled
                            ? CorsaCanProtocol::BusLifecycleEvent::STOPPED
                            : (current.initialized
                                ? CorsaCanProtocol::BusLifecycleEvent::STARTED
                                : CorsaCanProtocol::BusLifecycleEvent::
                                    RECOVERY_FAILED),
                        current.initialized ? 0U :
                            static_cast<std::uint32_t>(
                                current.initReport.failure)))
                    lifecyclePublication.markPublished(bus,generation);
            }
        }
        for (std::uint8_t bus = 0;
             bus < CorsaCanProtocol::ACTIVE_BUS_COUNT;
             ++bus)
        {
            const BusStatistics summary = statistics(bus);
            if (observed[bus])
            {
                const BusStatistics& old = previous[bus];
                if (summary.rxOverflowEvents != old.rxOverflowEvents)
                    Serial.printf(
                        "[CAN%u] RX overflow event delta=%lu total=%lu "
                        "EFLG=%02X rx0=%lu rx1=%lu sequence_gap_min=1\n",
                        static_cast<unsigned>(bus),
                        static_cast<unsigned long>(
                            summary.rxOverflowEvents -
                            old.rxOverflowEvents),
                        static_cast<unsigned long>(
                            summary.rxOverflowEvents),
                        summary.health.eflg,
                        static_cast<unsigned long>(
                            summary.rx0OverflowEvents),
                        static_cast<unsigned long>(
                            summary.rx1OverflowEvents));
                if (summary.healthSpiFailures != old.healthSpiFailures)
                    Serial.printf(
                        "[CAN%u] SPI health failure delta=%lu total=%lu "
                        "CANSTAT=%02X EFLG=%02X\n",
                        static_cast<unsigned>(bus),
                        static_cast<unsigned long>(
                            summary.healthSpiFailures -
                            old.healthSpiFailures),
                        static_cast<unsigned long>(
                            summary.healthSpiFailures),
                        summary.health.canstat,
                        summary.health.eflg);
                if (summary.errorWarningEvents != old.errorWarningEvents ||
                    summary.errorPassiveEvents != old.errorPassiveEvents ||
                    summary.busOffEvents != old.busOffEvents)
                    Serial.printf(
                        "[CAN%u] CAN error EFLG=%02X TEC=%u REC=%u "
                        "warning=%lu passive=%lu bus_off=%lu\n",
                        static_cast<unsigned>(bus),
                        summary.health.eflg,
                        summary.health.tec,
                        summary.health.rec,
                        static_cast<unsigned long>(
                            summary.errorWarningEvents),
                        static_cast<unsigned long>(
                            summary.errorPassiveEvents),
                        static_cast<unsigned long>(
                            summary.busOffEvents));
                if (summary.modeMismatchEvents != old.modeMismatchEvents ||
                    summary.configurationMismatchEvents !=
                        old.configurationMismatchEvents)
                    Serial.printf(
                        "[CAN%u] MCP state mismatch mode=%u config=%u "
                        "CANSTAT=%02X CNF=%02X/%02X/%02X CANINTE=%02X\n",
                        static_cast<unsigned>(bus),
                        summary.modeMismatch ? 1U : 0U,
                        summary.configurationMismatch ? 1U : 0U,
                        summary.health.canstat,
                        summary.health.cnf1,
                        summary.health.cnf2,
                        summary.health.cnf3,
                        summary.health.caninte);
                if (summary.transientHealthMismatchEvents !=
                    old.transientHealthMismatchEvents)
                    Serial.printf(
                        "[CAN%u] transient health mismatch not confirmed "
                        "total=%lu first=%02X/%02X CNF=%02X/%02X/%02X "
                        "INTE=%02X RXB=%02X/%02X "
                        "confirm=%02X/%02X CNF=%02X/%02X/%02X "
                        "INTE=%02X RXB=%02X/%02X\n",
                        static_cast<unsigned>(bus),
                        static_cast<unsigned long>(
                            summary.transientHealthMismatchEvents),
                        summary.lastTransientHealth.canstat,
                        summary.lastTransientHealth.canctrl,
                        summary.lastTransientHealth.cnf1,
                        summary.lastTransientHealth.cnf2,
                        summary.lastTransientHealth.cnf3,
                        summary.lastTransientHealth.caninte,
                        summary.lastTransientHealth.rxb0ctrl,
                        summary.lastTransientHealth.rxb1ctrl,
                        summary.health.canstat,
                        summary.health.canctrl,
                        summary.health.cnf1,
                        summary.health.cnf2,
                        summary.health.cnf3,
                        summary.health.caninte,
                        summary.health.rxb0ctrl,
                        summary.health.rxb1ctrl);
                if (summary.intStuckLowEvents != old.intStuckLowEvents)
                    Serial.printf(
                        "[CAN%u] INT stuck LOW event delta=%lu total=%lu "
                        "state=%u low_since_us=%llu\n",
                        static_cast<unsigned>(bus),
                        static_cast<unsigned long>(
                            summary.intStuckLowEvents -
                            old.intStuckLowEvents),
                        static_cast<unsigned long>(
                            summary.intStuckLowEvents),
                        static_cast<unsigned>(summary.intState),
                        static_cast<unsigned long long>(
                            summary.intLowSinceUs));
                if (summary.readErrors != old.readErrors ||
                    summary.spiErrors != old.spiErrors ||
                    summary.spiReadbackMismatches !=
                        old.spiReadbackMismatches)
                    Serial.printf(
                        "[CAN%u] read diagnostics read=%lu spi=%lu "
                        "verify=%lu status=%02X buffer=%u "
                        "ctrl=%02X type=%02X/%02X fast=%u rb=%u match=%u "
                        "all_ff=%u\n",
                        static_cast<unsigned>(bus),
                        static_cast<unsigned long>(summary.readErrors),
                        static_cast<unsigned long>(summary.spiErrors),
                        static_cast<unsigned long>(
                            summary.spiReadbackMismatches),
                        summary.lastReadFailure.readStatus,
                        static_cast<unsigned>(
                            summary.lastReadFailure.rxBuffer),
                        summary.lastReadFailure.firstRxControl,
                        summary.lastReadFailure.rxStatusMessageType,
                        summary.lastReadFailure.rawMessageType,
                        summary.lastReadFailure.fastReadPerformed ? 1U : 0U,
                        summary.lastReadFailure.readbackPerformed ? 1U : 0U,
                        summary.lastReadFailure.readbackMatch ? 1U : 0U,
                        summary.lastReadFailure.allOnesPayload ? 1U : 0U);
                if (old.initialized && !summary.initialized)
                    Serial.printf(
                        "[CAN%u] controller offline; retry pending "
                        "CANSTAT=%02X EFLG=%02X\n",
                        static_cast<unsigned>(bus),
                        summary.health.canstat,
                        summary.health.eflg);
            }
            previous[bus] = summary;
            observed[bus] = true;
        }

        if (static_cast<std::uint32_t>(
                nowMs - lastSummaryMs) >= SUMMARY_INTERVAL_MS)
        {
            lastSummaryMs = nowMs;
            for (std::uint8_t bus = 0;
                 bus < CorsaCanProtocol::ACTIVE_BUS_COUNT;
                 ++bus)
            {
                const BusStatistics summary = previous[bus];
                Serial.printf(
                    "[CAN%u] RX=%llu burst=%lu/%lu EFLG=%02X TEC=%u "
                    "REC=%u read=%lu spi=%lu verify=%lu fast=%llu "
                    "rb=%llu ovr=%lu rx_cs=%llu health_slice=%llu "
                    "health_total=%llu hdef=%lu raw=%u/%lu "
                    "irq=%lu/%lu irq_us=%lu irq_core=%u post_us=%llu\n",
                    static_cast<unsigned>(bus),
                    static_cast<unsigned long long>(summary.received),
                    static_cast<unsigned long>(summary.lastReadBurst),
                    static_cast<unsigned long>(summary.maxReadBurst),
                    summary.health.eflg,
                    summary.health.tec,
                    summary.health.rec,
                    static_cast<unsigned long>(summary.readErrors),
                    static_cast<unsigned long>(summary.spiErrors),
                    static_cast<unsigned long>(
                        summary.spiReadbackMismatches),
                    static_cast<unsigned long long>(
                        summary.driverStatistics.fastRxReads),
                    static_cast<unsigned long long>(
                        summary.driverStatistics.readbackChecks),
                    static_cast<unsigned long>(
                        summary.rxOverflowEvents),
                    static_cast<unsigned long long>(
                        summary.maxRxCriticalUs),
                    static_cast<unsigned long long>(
                        summary.maxHealthSliceUs),
                    static_cast<unsigned long long>(
                        summary.maxHealthSnapshotUs),
                    static_cast<unsigned long>(
                        summary.healthSliceDeferrals),
                    static_cast<unsigned>(rawQueueDepth()),
                    static_cast<unsigned long>(
                        rawQueueHighWatermark()),
                    static_cast<unsigned long>(summary.intFallingEdges),
                    static_cast<unsigned long>(
                        summary.interruptDispatchSamples),
                    static_cast<unsigned long>(
                        summary.maxInterruptDispatchUs),
                    static_cast<unsigned>(readerInterruptCores_[bus]),
                    static_cast<unsigned long long>(
                        summary.maxPostRxUs));
            }
            const RawPipelineStatistics raw = rawPipelineStatistics();
            Serial.printf(
                "[RAW] depth=%lu hwm=%lu qdrop=%lu enqueue=%lu "
                "send=%lu stale=%lu\n",
                static_cast<unsigned long>(raw.queueDepth),
                static_cast<unsigned long>(raw.queueHighWatermark),
                static_cast<unsigned long>(raw.queueDroppedOldest),
                static_cast<unsigned long>(raw.enqueueFailures),
                static_cast<unsigned long>(raw.sendFailures),
                static_cast<unsigned long>(raw.staleFrames));
        }
    }
#endif
}

bool Can::Service::tryReadHealthSlice(
    std::uint8_t bus,
    Mcp2515Driver& current,
    Mcp2515HealthSlice slice,
    Mcp2515Health& health,
    Mcp2515DriverStatistics& driverStatistics,
    bool allowAssertedInterrupt)
{
    if (xSemaphoreTake(mutexes_[bus],0) != pdTRUE)
    {
        portENTER_CRITICAL(&statsMux_);
        ++stats_[bus].healthSliceDeferrals;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }

    if (!allowAssertedInterrupt &&
        digitalRead(BUS_CONFIG[bus].interruptPin) == LOW)
    {
        xSemaphoreGive(mutexes_[bus]);
        portENTER_CRITICAL(&statsMux_);
        ++stats_[bus].healthSliceDeferrals;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }

    const std::uint64_t startedUs =
        static_cast<std::uint64_t>(esp_timer_get_time());
    const bool read = current.readHealthSlice(slice,health);
    const std::uint8_t overflowFlags =
        read && slice == Mcp2515HealthSlice::INTERRUPTS
            ? static_cast<std::uint8_t>(health.eflg & 0xC0U)
            : 0U;
    if (overflowFlags != 0U)
    {
        // Overflow flags are sticky. Clear them in the same bounded fault-path
        // critical section so one event is not counted in later snapshots.
        current.clearRxOverflow();
    }
    else if (read && slice == Mcp2515HealthSlice::INTERRUPTS &&
             (health.canintf & 0x20U) != 0U)
    {
        current.acknowledgeErrorInterrupt();
    }
    if (read && slice == Mcp2515HealthSlice::INTERRUPTS)
        driverStatistics = current.driverStatistics();
    const std::uint64_t finishedUs =
        static_cast<std::uint64_t>(esp_timer_get_time());
    xSemaphoreGive(mutexes_[bus]);

    portENTER_CRITICAL(&statsMux_);
    stats_[bus].maxHealthSliceUs = std::max(
        stats_[bus].maxHealthSliceUs,finishedUs - startedUs);
    if (overflowFlags != 0U)
    {
        // Count the loss before returning to RX. A full static snapshot can
        // remain deferred indefinitely on a dense bus, so publication must
        // not be the point at which a sticky hardware loss becomes visible.
        ++sequences_[bus];
        ++stats_[bus].rxOverflowEvents;
        if ((overflowFlags & 0x40U) != 0U)
            ++stats_[bus].rx0OverflowEvents;
        if ((overflowFlags & 0x80U) != 0U)
            ++stats_[bus].rx1OverflowEvents;
    }
    portEXIT_CRITICAL(&statsMux_);
    // publishHealth must not count the same sticky event a second time.
    health.eflg = static_cast<std::uint8_t>(health.eflg & 0x3FU);
    return read;
}

void Can::Service::publishHealth(
    std::uint8_t bus,
    const Mcp2515Health& firstHealth,
    const Mcp2515Health* confirmation,
    const Mcp2515DriverStatistics& driverStatistics,
    std::uint64_t snapshotDurationUs)
{
    const Mcp2515InitReport report = statistics(bus).initReport;
    Mcp2515Health health = confirmation == nullptr
        ? firstHealth
        : *confirmation;
    HealthClassification classification =
        classifyHealth(firstHealth,report);
    bool transientHealthMismatch = false;
    if (classification.requiresRecovery)
    {
        // The reader state machine always supplies a second interleaved
        // snapshot before a live controller is marked for recovery.
        if (confirmation == nullptr)return;
        const HealthClassification confirmationClassification =
            classifyHealth(*confirmation,report);
        const bool confirmed = requiresConfirmedRecovery(
            firstHealth,*confirmation,report);
        transientHealthMismatch = !confirmed;

        const bool firstOverflow = classification.overflow;
        const bool firstErrorWarning = classification.errorWarning;
        const bool firstErrorPassive = classification.errorPassive;
        const bool firstBusOff = classification.busOff;
        classification = confirmationClassification;
        classification.overflow =
            classification.overflow || firstOverflow;
        classification.errorWarning =
            classification.errorWarning || firstErrorWarning;
        classification.errorPassive =
            classification.errorPassive || firstErrorPassive;
        classification.busOff =
            classification.busOff || firstBusOff;
        classification.requiresRecovery = confirmed;
    }
    const bool allOnes =
        healthIsFilledWith(firstHealth,0xFF) ||
        healthIsFilledWith(health,0xFF);
    const bool allZero =
        healthIsFilledWith(firstHealth,0x00) ||
        healthIsFilledWith(health,0x00);
    const bool overflow = classification.overflow;
    const std::uint8_t observedEflg = static_cast<std::uint8_t>(
        firstHealth.eflg | health.eflg);

    const bool errorWarning = classification.errorWarning;
    const bool errorPassive = classification.errorPassive;
    const bool busOff = classification.busOff;
    const bool modeMismatch = classification.modeMismatch;
    const bool configurationMismatch =
        classification.configurationMismatch;
    const bool requiresRecovery = classification.requiresRecovery;

    bool firstSample = false;
    bool wasInitialized = false;

    portENTER_CRITICAL(&statsMux_);
    const Mcp2515Health previous = stats_[bus].health;
    const bool previousModeMismatch = stats_[bus].modeMismatch;
    const bool previousConfigurationMismatch =
        stats_[bus].configurationMismatch;
    firstSample = stats_[bus].healthSamples == 0;
    wasInitialized = stats_[bus].initialized;

    ++stats_[bus].healthSamples;
    stats_[bus].maxHealthSnapshotUs = std::max(
        stats_[bus].maxHealthSnapshotUs,snapshotDurationUs);
    stats_[bus].lastHealthUs =
        static_cast<std::uint64_t>(esp_timer_get_time());
    stats_[bus].health = health;
    stats_[bus].driverStatistics = driverStatistics;
    stats_[bus].modeMismatch = modeMismatch;
    stats_[bus].configurationMismatch = configurationMismatch;
    if (transientHealthMismatch)
    {
        ++stats_[bus].transientHealthMismatchEvents;
        stats_[bus].lastTransientHealth = firstHealth;
    }
    if (requiresRecovery)stats_[bus].initialized = false;

    if (allOnes || allZero)
    {
        ++stats_[bus].healthSpiFailures;
    }
    if (allOnes)++stats_[bus].healthAllOnesFailures;
    if (allZero)++stats_[bus].healthAllZeroFailures;

    const bool previousErrorWarning = (previous.eflg & 0x07U) != 0U;
    if (errorWarning && (firstSample || !previousErrorWarning))
    {
        ++stats_[bus].errorWarningEvents;
    }

    const bool previousErrorPassive = (previous.eflg & 0x18U) != 0U;
    if (errorPassive && (firstSample || !previousErrorPassive))
    {
        ++stats_[bus].errorPassiveEvents;
    }

    const bool previousBusOff = (previous.eflg & 0x20U) != 0U;
    if (busOff && (firstSample || !previousBusOff))
    {
        ++stats_[bus].busOffEvents;
    }

    if (overflow)
    {
        // EFLG доказывает потерю минимум одного кадра, но точного числа MCP2515
        // не хранит. Один пропуск sequence передаёт Core честную нижнюю границу.
        ++sequences_[bus];
        ++stats_[bus].rxOverflowEvents;
        if ((observedEflg & 0x40U) != 0U)
            ++stats_[bus].rx0OverflowEvents;
        if ((observedEflg & 0x80U) != 0U)
            ++stats_[bus].rx1OverflowEvents;
    }

    if (modeMismatch && (firstSample || !previousModeMismatch))
    {
        ++stats_[bus].modeMismatchEvents;
    }
    if (configurationMismatch &&
        (firstSample || !previousConfigurationMismatch))
    {
        ++stats_[bus].configurationMismatchEvents;
    }
    portEXIT_CRITICAL(&statsMux_);

    if (requiresRecovery && wasInitialized)
    {
        const std::uint32_t reason =
            static_cast<std::uint32_t>(health.eflg) |
            (static_cast<std::uint32_t>(health.canstat) << 8U) |
            (static_cast<std::uint32_t>(health.canctrl) << 16U);
        sendLifecycle(
            bus,
            CorsaCanProtocol::BusLifecycleEvent::RECOVERY_STARTED,
            reason);
    }
}

void Can::Service::updateIntState(
    std::uint8_t bus,
    std::uint8_t state,
    std::uint64_t nowUs)
{
    portENTER_CRITICAL(&statsMux_);
    if (stats_[bus].intState != state)
    {
        if (state == LOW)
        {
            ++stats_[bus].intFallingEdges;
            stats_[bus].intLowSinceUs = nowUs;
        }
        else
        {
            ++stats_[bus].intRisingEdges;
            stats_[bus].intLowSinceUs = 0;
        }
        stats_[bus].intState = state;
        stats_[bus].intLastChangeUs = nowUs;
    }
    portEXIT_CRITICAL(&statsMux_);
}

void Can::Service::recordReadFailure(
    std::uint8_t bus,
    ReadResult result,
    const Mcp2515ReadDiagnostics& diagnostics)
{
    portENTER_CRITICAL(&statsMux_);
    ++stats_[bus].readErrors;
    stats_[bus].lastReadFailure = diagnostics;
    if (result == ReadResult::SPI_ERROR)++stats_[bus].spiErrors;
    else if (result == ReadResult::SPI_READBACK_MISMATCH)
        ++stats_[bus].spiReadbackMismatches;
    else if (result == ReadResult::INVALID_FRAME)
        ++stats_[bus].invalidFrames;
    portEXIT_CRITICAL(&statsMux_);
}

bool Can::Service::submitSwcanRaw(const Frame& frame)
{
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    (void)frame;
    return false;
#else
    if (!Swcan::ENABLED || frame.bus!=Swcan::BUS ||
        !frameValid(frame,true))return false;
    return queueRaw(frame);
#endif
}

bool Can::Service::queueRaw(const Frame& frame)
{
    if (frame.bus >= rawRings_.size())
    {
        portENTER_CRITICAL(&statsMux_);
        ++rawEnqueueFailures_;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }
    if (rawRings_[frame.bus].tryPush(frame))return true;

    portENTER_CRITICAL(&statsMux_);
    ++rawEnqueueFailures_;
    portEXIT_CRITICAL(&statsMux_);
    return false;
}

std::uint32_t Can::Service::rawQueueDepth() const
{
    std::uint32_t depth = 0;
    for (const auto& ring : rawRings_)depth += ring.size();
    return depth;
}

void Can::Service::rawLoop()
{
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    vTaskDelete(nullptr);
#else
    for (;;)
    {
        bool processed = false;
        for (std::uint8_t bus = 0;
             bus < rawRings_.size();
             ++bus)
        {
            Frame frame;
            if (!rawRings_[bus].tryPop(frame))continue;
            processed = true;

            const std::uint64_t now =
                static_cast<std::uint64_t>(esp_timer_get_time());
            if (now >= frame.timestampUs &&
                now - frame.timestampUs > RAW_MAX_AGE_US)
            {
                portENTER_CRITICAL(&statsMux_);
                ++staleRawFrames_;
                portEXIT_CRITICAL(&statsMux_);
                continue;
            }

            std::array<
                std::uint8_t,
                CorsaCanProtocol::RawFrame::VALUE_SIZE> value{};
            if (!Protocol::encodeRawCanValue(
                    frame,value.data(),value.size()) ||
                !tcpClient_.sendValueAt(
                    TelemetryIds::RAW_CAN_FRAME,
                    value.data(),
                    value.size(),
                    static_cast<std::uint32_t>(
                        frame.timestampUs / 1000ULL),
                    static_cast<std::uint32_t>(
                        RAW_MAX_AGE_US / 1000ULL)))
            {
                portENTER_CRITICAL(&statsMux_);
                ++rawSendFailures_;
                portEXIT_CRITICAL(&statsMux_);
            }
        }
        if (!processed)vTaskDelay(pdMS_TO_TICKS(1));
    }
#endif
}

void Can::Service::submitCoreTx(const TxRequest& request)
{
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    // USB V2 authorizes and responds in main.cpp through RawTransport.
    // No Core/TCP session exists in this profile.
    (void)request;
    return;
#else
    TxOutcome immediate;
    if (request.requestId == 0)
    {
        immediate.status =
            CorsaCanProtocol::TxStatus::INVALID_REQUEST_ID;
        sendTxResult(request,immediate);
        return;
    }
    if (request.sessionGeneration == 0 ||
        request.sessionGeneration != tcpClient_.connectionGeneration())
    {
        immediate.status = CorsaCanProtocol::TxStatus::STALE_SESSION;
        sendTxResult(request,immediate);
        return;
    }
    if (!started_.load())
    {
        immediate.status = CorsaCanProtocol::TxStatus::CONTROLLER_DISABLED;
        sendTxResult(request,immediate);
        return;
    }
    if (request.frame.bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT ||
        driver(request.frame.bus) == nullptr)
    {
        immediate.status = CorsaCanProtocol::TxStatus::INVALID_BUS;
        sendTxResult(request,immediate);
        return;
    }
    if (!CorsaCanProtocol::flags_valid(request.frame.flags) ||
        !CorsaCanProtocol::can_id_valid(
            request.frame.id,request.frame.flags))
    {
        immediate.status = CorsaCanProtocol::TxStatus::INVALID_CAN_ID;
        sendTxResult(request,immediate);
        return;
    }
    if (!CorsaCanProtocol::dlc_valid(request.frame.dlc))
    {
        immediate.status = CorsaCanProtocol::TxStatus::INVALID_DLC;
        sendTxResult(request,immediate);
        return;
    }

    TxDeduplicator<64>::Decision dedupDecision;
    portENTER_CRITICAL(&statsMux_);
    dedupDecision = txDeduplicator_.accept(request);
    portEXIT_CRITICAL(&statsMux_);

    if (dedupDecision.action ==
        TxDeduplicator<64>::Action::CONFLICT)
    {
        immediate.status =
            CorsaCanProtocol::TxStatus::REQUEST_ID_CONFLICT;
        sendTxResult(request,immediate);
        return;
    }
    if (dedupDecision.action ==
        TxDeduplicator<64>::Action::DUPLICATE_PENDING)
        return;
    if (dedupDecision.action ==
        TxDeduplicator<64>::Action::REPLAY_COMPLETED)
    {
        sendTxResult(request,dedupDecision.replayOutcome);
        return;
    }
    if (dedupDecision.action == TxDeduplicator<64>::Action::FULL)
    {
        immediate.status = CorsaCanProtocol::TxStatus::TX_QUEUE_FULL;
        sendTxResult(request,immediate);
        return;
    }

    QueuedTx queued;
    queued.kind = QueuedTx::Kind::CORE;
    queued.request = request;
    if (xQueueSend(txQueue_,&queued,0) != pdTRUE)
    {
        immediate.status = CorsaCanProtocol::TxStatus::TX_QUEUE_FULL;
        immediate.timestampUs =
            static_cast<std::uint64_t>(esp_timer_get_time());
        portENTER_CRITICAL(&statsMux_);
        txDeduplicator_.completeAt(dedupDecision.index,immediate);
        ++stats_[request.frame.bus].txRejected;
        portEXIT_CRITICAL(&statsMux_);
        sendTxResult(request,immediate);
    }
#endif
}

bool Can::Service::submitInternalTx(
    const Frame& frame,InternalTxCompletion completion)
{
    if (!started_.load() || txQueue_ == nullptr || !frameValid(frame))
        return false;

    QueuedTx queued;
    queued.kind = QueuedTx::Kind::INTERNAL;
    queued.request.frame = frame;
    queued.internalCompletion = completion;
    return xQueueSend(txQueue_,&queued,0) == pdTRUE;
}

Can::TxOutcome Can::Service::transmit(const Frame& frame)
{
    TxOutcome outcome;
    if (!started_.load() || txQueue_ == nullptr ||
        synchronousTxMutex_ == nullptr)
    {
        outcome.status = CorsaCanProtocol::TxStatus::CONTROLLER_DISABLED;
        return outcome;
    }
    if (xSemaphoreTake(
            synchronousTxMutex_,pdMS_TO_TICKS(500)) != pdTRUE)
    {
        outcome.status = CorsaCanProtocol::TxStatus::TX_QUEUE_FULL;
        return outcome;
    }

    ulTaskNotifyTake(pdTRUE,0);
    QueuedTx queued;
    queued.kind = QueuedTx::Kind::SYNCHRONOUS;
    queued.request.frame = frame;
    portENTER_CRITICAL(&statsMux_);
    queued.synchronousToken = ++synchronousToken_;
    if (queued.synchronousToken == 0)
        queued.synchronousToken = ++synchronousToken_;
    activeSynchronousToken_ = queued.synchronousToken;
    synchronousWaiter_ = xTaskGetCurrentTaskHandle();
    portEXIT_CRITICAL(&statsMux_);

    if (xQueueSend(txQueue_,&queued,pdMS_TO_TICKS(50)) != pdTRUE)
    {
        portENTER_CRITICAL(&statsMux_);
        activeSynchronousToken_ = 0;
        synchronousWaiter_ = nullptr;
        portEXIT_CRITICAL(&statsMux_);
        xSemaphoreGive(synchronousTxMutex_);
        outcome.status = CorsaCanProtocol::TxStatus::TX_QUEUE_FULL;
        return outcome;
    }

    if (ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(2000)) == 0)
    {
        portENTER_CRITICAL(&statsMux_);
        activeSynchronousToken_ = 0;
        synchronousWaiter_ = nullptr;
        portEXIT_CRITICAL(&statsMux_);
        outcome.status = CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
        outcome.delivery = TxDelivery::UNKNOWN;
    }
    else
    {
        portENTER_CRITICAL(&statsMux_);
        outcome = synchronousOutcome_;
        activeSynchronousToken_ = 0;
        synchronousWaiter_ = nullptr;
        portEXIT_CRITICAL(&statsMux_);
    }
    xSemaphoreGive(synchronousTxMutex_);
    return outcome;
}

bool Can::Service::configureBus(
    std::uint8_t bus,
    bool enabled,
    std::uint32_t speedHz,
    bool listenOnly)
{
    if (!started_.load() || !profileBusEnabled(bus) ||
        bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT)return false;
    Mcp2515Driver* current = driver(bus);
    if (current == nullptr || mutexes_[bus] == nullptr)return false;

    if (TRANSMIT_SAFETY_LOCK && enabled && !listenOnly)
    {
        Serial.printf(
            "[CAN%u] normal-mode отклонён пассивной защитой\n",bus);
        return false;
    }

    const bool speedValid = speedHz == BUS_CONFIG[bus].canSpeedHz ||
        (BUS_CONFIG[bus].canSpeedHz == 95238U && speedHz == 95000U);
    if ((enabled && !speedValid) ||
        (!enabled && speedHz != 0U && !speedValid))
        return false;

    if (enabled)
    {
        portENTER_CRITICAL(&statsMux_);
        desiredEnabled_[bus] = true;
        runtimeConfig_[bus].canSpeedHz =
            speedHz == 95000U ? 95238U : speedHz;
        runtimeConfig_[bus].listenOnly = listenOnly;
        portEXIT_CRITICAL(&statsMux_);
        const bool configured = initializeBus(bus,true,false);
        sendLifecycle(
            bus,
            configured
                ? CorsaCanProtocol::BusLifecycleEvent::RECONFIGURED
                : CorsaCanProtocol::BusLifecycleEvent::RECOVERY_FAILED,
            configured ? 0U :
                static_cast<std::uint32_t>(
                    statistics(bus).initReport.failure));
        return configured;
    }

    if (xSemaphoreTake(mutexes_[bus],pdMS_TO_TICKS(250)) != pdTRUE)
        return false;
    current->disable();
    xSemaphoreGive(mutexes_[bus]);

    portENTER_CRITICAL(&statsMux_);
    desiredEnabled_[bus] = false;
    stats_[bus].initialized = false;
    portEXIT_CRITICAL(&statsMux_);
    Serial.printf("[CAN%u] отключён диагностической командой\n",bus);
    sendLifecycle(
        bus,CorsaCanProtocol::BusLifecycleEvent::STOPPED,0);
    return true;
}

void Can::Service::txLoop()
{
    for (;;)
    {
        QueuedTx queued;
        if (xQueueReceive(txQueue_,&queued,portMAX_DELAY) != pdTRUE)continue;
        TxOutcome outcome = executeTransmit(queued.request.frame);
        if (outcome.timestampUs == 0)
            outcome.timestampUs =
                static_cast<std::uint64_t>(esp_timer_get_time());
        Serial.printf(
            "[CAN TX] source=%u request=%lu bus=%u id=%08lX "
            "status=%u buffer=%u\n",
            static_cast<unsigned>(queued.kind),
            static_cast<unsigned long>(queued.request.requestId),
            static_cast<unsigned>(queued.request.frame.bus),
            static_cast<unsigned long>(queued.request.frame.id),
            static_cast<unsigned>(outcome.status),
            static_cast<unsigned>(outcome.txBuffer));
        if (queued.kind == QueuedTx::Kind::CORE)
        {
            TxRequest replyRequest = queued.request;
            portENTER_CRITICAL(&statsMux_);
            std::uint32_t replyGeneration =
                replyRequest.sessionGeneration;
            if (txDeduplicator_.complete(
                    queued.request,outcome,replyGeneration))
                replyRequest.sessionGeneration = replyGeneration;
            portEXIT_CRITICAL(&statsMux_);
            sendTxResult(replyRequest,outcome);
        }
        else if (queued.kind == QueuedTx::Kind::SYNCHRONOUS)
        {
            TaskHandle_t waiter = nullptr;
            portENTER_CRITICAL(&statsMux_);
            if (activeSynchronousToken_ == queued.synchronousToken)
            {
                synchronousOutcome_ = outcome;
                waiter = synchronousWaiter_;
            }
            portEXIT_CRITICAL(&statsMux_);
            if (waiter != nullptr)xTaskNotifyGive(waiter);
        }
        else if (queued.internalCompletion != nullptr)
        {
            queued.internalCompletion(outcome);
        }
    }
}

void Can::Service::sendTxResult(
    const TxRequest& request,
    const TxOutcome& outcome)
{
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    (void)request;
    (void)outcome;
    return;
#else
    TxResult result;
    result.bus = request.frame.bus;
    result.status = outcome.status;
    result.txBuffer = outcome.txBuffer;
    result.requestId = request.requestId;
    result.canId = request.frame.id;
    result.timestampUs = outcome.timestampUs != 0
        ? outcome.timestampUs
        : static_cast<std::uint64_t>(esp_timer_get_time());

    std::array<std::uint8_t,CorsaCanProtocol::TxResult::VALUE_SIZE> value{};
    if (Protocol::encodeTxResultValue(result,value.data(),value.size()))
        tcpClient_.sendCriticalValue(
            TelemetryIds::CAN_TX_RESULT,
            value.data(),
            value.size(),
            request.sessionGeneration);
#endif
}

Can::TxOutcome Can::Service::executeTransmit(const Frame& frame)
{
    TxOutcome outcome;
    if (TRANSMIT_SAFETY_LOCK)
    {
        outcome.status = CorsaCanProtocol::TxStatus::LISTEN_ONLY;
        accountTxOutcome(frame.bus,outcome);
        return outcome;
    }
    if (!started_.load())
    {
        outcome.status = CorsaCanProtocol::TxStatus::CONTROLLER_DISABLED;
        return outcome;
    }
    if (frame.bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT ||
        driver(frame.bus) == nullptr)
    {
        outcome.status = CorsaCanProtocol::TxStatus::INVALID_BUS;
        return outcome;
    }
    if (!CorsaCanProtocol::flags_valid(frame.flags) ||
        !CorsaCanProtocol::can_id_valid(frame.id,frame.flags))
    {
        outcome.status = CorsaCanProtocol::TxStatus::INVALID_CAN_ID;
        accountTxOutcome(frame.bus,outcome);
        return outcome;
    }
    if (!CorsaCanProtocol::dlc_valid(frame.dlc))
    {
        outcome.status = CorsaCanProtocol::TxStatus::INVALID_DLC;
        accountTxOutcome(frame.bus,outcome);
        return outcome;
    }
    if ((frame.flags & CorsaCanProtocol::FLAG_RTR) != 0U)
        for (const std::uint8_t value : frame.data)
            if (value != 0U)
            {
                outcome.status =
                    CorsaCanProtocol::TxStatus::INVALID_DLC;
                accountTxOutcome(frame.bus,outcome);
                return outcome;
            }

    BusConfiguration config;
    bool enabled = false;
    bool initialized = false;
    portENTER_CRITICAL(&statsMux_);
    config = runtimeConfig_[frame.bus];
    enabled = desiredEnabled_[frame.bus];
    initialized = stats_[frame.bus].initialized;
    portEXIT_CRITICAL(&statsMux_);
    if (!enabled || !initialized)
    {
        outcome.status = CorsaCanProtocol::TxStatus::CONTROLLER_DISABLED;
        accountTxOutcome(frame.bus,outcome);
        return outcome;
    }
    if (config.listenOnly)
    {
        outcome.status = CorsaCanProtocol::TxStatus::LISTEN_ONLY;
        accountTxOutcome(frame.bus,outcome);
        return outcome;
    }

    Mcp2515Driver* current = driver(frame.bus);
    TxOperation operation;
    if (xSemaphoreTake(
            mutexes_[frame.bus],pdMS_TO_TICKS(20)) != pdTRUE)
    {
        outcome.status = CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
        portENTER_CRITICAL(&statsMux_);
        ++stats_[frame.bus].mutexTimeouts;
        portEXIT_CRITICAL(&statsMux_);
        accountTxOutcome(frame.bus,outcome);
        return outcome;
    }
    const bool pending =
        current->beginSendFrame(frame,operation,outcome,20);
    xSemaphoreGive(mutexes_[frame.bus]);
    if (!pending)
    {
        accountTxOutcome(frame.bus,outcome);
        return outcome;
    }

    const std::uint32_t startedAtMs = millis();
    for (;;)
    {
        const std::uint32_t elapsed =
            static_cast<std::uint32_t>(millis() - startedAtMs);
        if (xSemaphoreTake(
                mutexes_[frame.bus],pdMS_TO_TICKS(5)) == pdTRUE)
        {
            const bool completed =
                current->pollSendFrame(operation,elapsed,outcome);
            xSemaphoreGive(mutexes_[frame.bus]);
            if (completed)break;
        }
        else
        {
            portENTER_CRITICAL(&statsMux_);
            ++stats_[frame.bus].mutexTimeouts;
            portEXIT_CRITICAL(&statsMux_);
        }
        if (elapsed >= 50U)
        {
            outcome.status = CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
            outcome.delivery = TxDelivery::UNKNOWN;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    accountTxOutcome(frame.bus,outcome);
    return outcome;
}

void Can::Service::accountTxOutcome(
    std::uint8_t bus,
    const TxOutcome& outcome)
{
    if (bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT)return;
    portENTER_CRITICAL(&statsMux_);
    if (outcome.status != CorsaCanProtocol::TxStatus::SENT)
    {
        if (outcome.status == CorsaCanProtocol::TxStatus::ARBITRATION_LOST ||
            outcome.status == CorsaCanProtocol::TxStatus::MCP_TX_ERROR ||
            outcome.status == CorsaCanProtocol::TxStatus::MCP_TX_ABORTED ||
            outcome.status == CorsaCanProtocol::TxStatus::TX_TIMEOUT)
            ++stats_[bus].txErrors;
        else
            ++stats_[bus].txRejected;
    }
    portEXIT_CRITICAL(&statsMux_);
}

bool Can::Service::sendLifecycle(
    std::uint8_t bus,
    CorsaCanProtocol::BusLifecycleEvent event,
    std::uint32_t reason)
{
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    if (bus >= 3U)return false;
    std::uint8_t stateFlags = 0U;
    portENTER_CRITICAL(&statsMux_);
    if (desiredEnabled_[bus])stateFlags |= 0x01U;
    if (runtimeConfig_[bus].listenOnly)stateFlags |= 0x02U;
    if (stats_[bus].initialized)stateFlags |= 0x04U;
    const std::uint32_t sequence = lifecycleSequences_[bus]++;
    ++stats_[bus].lifecycleEvents;
    portEXIT_CRITICAL(&statsMux_);
    return usbTransport_.sendLifecycle(
        static_cast<std::uint8_t>(event),stateFlags,sequence,reason,
        static_cast<std::uint64_t>(esp_timer_get_time()));
#else
    if (bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT)return false;
    BusLifecycle lifecycle;
    lifecycle.bus = bus;
    lifecycle.event = event;
    lifecycle.reason = reason;
    lifecycle.timestampUs =
        static_cast<std::uint64_t>(esp_timer_get_time());
    portENTER_CRITICAL(&statsMux_);
    lifecycle.sequence = lifecycleSequences_[bus]++;
    if (desiredEnabled_[bus])
        lifecycle.stateFlags |=
            CorsaCanProtocol::BusLifecycle::STATE_ENABLED;
    if (runtimeConfig_[bus].listenOnly)
        lifecycle.stateFlags |=
            CorsaCanProtocol::BusLifecycle::STATE_LISTEN_ONLY;
    if (stats_[bus].initialized)
        lifecycle.stateFlags |=
            CorsaCanProtocol::BusLifecycle::STATE_HEALTHY;
    ++stats_[bus].lifecycleEvents;
    portEXIT_CRITICAL(&statsMux_);

    std::array<
        std::uint8_t,
        CorsaCanProtocol::BusLifecycle::VALUE_SIZE> value{};
    if (!Protocol::encodeBusLifecycleValue(
            lifecycle,value.data(),value.size()))
        return false;
    return tcpClient_.sendCriticalValue(
            TelemetryIds::CAN_BUS_LIFECYCLE,
            value.data(),
            value.size(),
            tcpClient_.connectionGeneration());
#endif
}

Can::Mcp2515Driver* Can::Service::driver(std::uint8_t bus)
{
    if (bus == 0)return &driver0_;
    if (bus == 1)return &driver1_;
    return nullptr;
}

Can::BusStatistics Can::Service::statistics(std::uint8_t bus) const
{
    const std::size_t index =
        bus < CorsaCanProtocol::ACTIVE_BUS_COUNT
            ? static_cast<std::size_t>(bus)
            : 0U;
    portENTER_CRITICAL(&statsMux_);
    const BusStatistics copy = stats_[index];
    portEXIT_CRITICAL(&statsMux_);
    return copy;
}

Can::BusConfiguration Can::Service::configuration(
    std::uint8_t bus) const
{
    const std::size_t index =
        bus < CorsaCanProtocol::MAX_BUS_COUNT ? bus : 0;
    portENTER_CRITICAL(&statsMux_);
    const BusConfiguration copy = runtimeConfig_[index];
    portEXIT_CRITICAL(&statsMux_);
    return copy;
}

bool Can::Service::busEnabled(std::uint8_t bus) const
{
    if (bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT)return false;
    portENTER_CRITICAL(&statsMux_);
    const bool desiredEnabled = desiredEnabled_[bus];
    portEXIT_CRITICAL(&statsMux_);
    return desiredEnabled && statistics(bus).initialized;
}

bool Can::Service::busListenOnly(std::uint8_t bus) const
{
    if (bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT)return true;
    portENTER_CRITICAL(&statsMux_);
    const bool listenOnly = runtimeConfig_[bus].listenOnly;
    portEXIT_CRITICAL(&statsMux_);
    return listenOnly;
}

bool Can::Service::transmitLocked() const
{
    return TRANSMIT_SAFETY_LOCK;
}

bool Can::Service::started() const
{
    return started_.load();
}

bool Can::Service::degraded() const
{
    return degraded_.load();
}

std::uint32_t Can::Service::busSpeed(std::uint8_t bus) const
{
    if (bus >= CorsaCanProtocol::ACTIVE_BUS_COUNT)return 0;
    portENTER_CRITICAL(&statsMux_);
    const std::uint32_t speed = runtimeConfig_[bus].canSpeedHz;
    portEXIT_CRITICAL(&statsMux_);
    return speed;
}

std::uint32_t Can::Service::droppedRawFrames() const
{
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    return 0U;
#else
    portENTER_CRITICAL(&statsMux_);
    const std::uint32_t local =
        rawQueueDroppedOldest_ + rawEnqueueFailures_ + rawSendFailures_;
    portEXIT_CRITICAL(&statsMux_);
    const Network::TcpStatistics tcp = tcpClient_.statistics();
    return local + tcp.rawDroppedOldest +
           tcp.rawWriteFailureDroppedPackets;
#endif
}

std::uint32_t Can::Service::staleRawFrames() const
{
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    return 0U;
#else
    portENTER_CRITICAL(&statsMux_);
    const std::uint32_t local = staleRawFrames_;
    portEXIT_CRITICAL(&statsMux_);
    return local + tcpClient_.staleRawCount();
#endif
}

std::uint32_t Can::Service::rawQueueHighWatermark() const
{
    portENTER_CRITICAL(&statsMux_);
    const std::uint32_t value = rawQueueHighWatermark_;
    portEXIT_CRITICAL(&statsMux_);
    return value;
}

Can::RawPipelineStatistics Can::Service::rawPipelineStatistics() const
{
    RawPipelineStatistics result;
#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
    return result;
#else
    portENTER_CRITICAL(&statsMux_);
    result.queueHighWatermark = rawQueueHighWatermark_;
    result.queueDroppedOldest = rawQueueDroppedOldest_;
    result.enqueueFailures = rawEnqueueFailures_;
    result.sendFailures = rawSendFailures_;
    result.staleFrames = staleRawFrames_;
    portEXIT_CRITICAL(&statsMux_);
    result.queueDepth = rawQueueDepth();
    return result;
#endif
}

std::uint32_t Can::Service::readerStackHighWaterBytes(
    std::uint8_t bus) const
{
    if (bus >= readerTasks_.size() || readerTasks_[bus] == nullptr)return 0;
    return static_cast<std::uint32_t>(
        uxTaskGetStackHighWaterMark(readerTasks_[bus]));
}

std::uint32_t Can::Service::rawTaskStackHighWaterBytes() const
{
    return rawTask_ == nullptr ? 0U : static_cast<std::uint32_t>(
        uxTaskGetStackHighWaterMark(rawTask_));
}

std::uint32_t Can::Service::txTaskStackHighWaterBytes() const
{
    return txTask_ == nullptr ? 0U : static_cast<std::uint32_t>(
        uxTaskGetStackHighWaterMark(txTask_));
}

std::uint32_t Can::Service::summaryTaskStackHighWaterBytes() const
{
    return summaryTask_ == nullptr ? 0U : static_cast<std::uint32_t>(
        uxTaskGetStackHighWaterMark(summaryTask_));
}

void Can::Service::readerTaskEntry(void* parameter)
{
    ReaderContext* context = static_cast<ReaderContext*>(parameter);
    context->service->readerLoop(context->bus);
}

void Can::Service::rawTaskEntry(void* parameter)
{
    static_cast<Service*>(parameter)->rawLoop();
}

void Can::Service::txTaskEntry(void* parameter)
{
    static_cast<Service*>(parameter)->txLoop();
}

void Can::Service::summaryTaskEntry(void* parameter)
{
    static_cast<Service*>(parameter)->summaryLoop();
}

void IRAM_ATTR Can::Service::interruptEntry(void* parameter)
{
    ReaderContext* context = static_cast<ReaderContext*>(parameter);
    if (context == nullptr || context->service == nullptr)return;

    const TaskHandle_t task =
        context->service->readerTasks_[context->bus];
    if (task == nullptr)return;

    ++context->service->readerInterruptSequences_[context->bus];
    context->service->readerInterruptCores_[context->bus] =
        static_cast<std::uint8_t>(xPortGetCoreID());
    context->service->readerInterruptMicros_[context->bus] =
        static_cast<std::uint32_t>(esp_timer_get_time());
    ++context->service->readerInterruptSequences_[context->bus];

    BaseType_t higherPriorityTaskWoken = pdFALSE;
    vTaskNotifyGiveFromISR(task,&higherPriorityTaskWoken);
    if (higherPriorityTaskWoken == pdTRUE)portYIELD_FROM_ISR();
}
