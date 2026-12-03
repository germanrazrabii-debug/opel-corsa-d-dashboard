#include "swcan_service.h"
#include "twai_no_retry.h"
#include <driver/gpio.h>
#include <driver/twai.h>
#include <esp_rom_gpio.h>
#include <esp_timer.h>
#include <soc/gpio_sig_map.h>
#include <freertos/task.h>
#include <algorithm>

namespace {
constexpr std::uint32_t TX_DEADLINE_MS = 100U;
constexpr std::uint32_t RETRY_MS = 1000U;
constexpr std::uint32_t ALERTS = TWAI_ALERT_TX_SUCCESS | TWAI_ALERT_TX_FAILED |
    TWAI_ALERT_BUS_ERROR | TWAI_ALERT_RX_QUEUE_FULL | TWAI_ALERT_RX_FIFO_OVERRUN |
    TWAI_ALERT_ERR_PASS | TWAI_ALERT_BUS_OFF | TWAI_ALERT_ARB_LOST;
}

void Can::SwcanService::preparePins() {
    const auto tx = static_cast<gpio_num_t>(Swcan::TX_GPIO);
    gpio_set_level(tx, 0);
    esp_rom_gpio_pad_select_gpio(tx);
    esp_rom_gpio_connect_out_signal(tx, SIG_GPIO_OUT_IDX, false, false);
    gpio_set_direction(tx, GPIO_MODE_OUTPUT);
    gpio_set_pull_mode(tx, GPIO_FLOATING);
    gpio_set_direction(static_cast<gpio_num_t>(Swcan::RX_GPIO), GPIO_MODE_INPUT);
    gpio_set_pull_mode(static_cast<gpio_num_t>(Swcan::RX_GPIO), GPIO_FLOATING);
}

bool Can::SwcanService::begin(Observer observer, Completion completion) {
    if (started_.exchange(true)) return true;
    preparePins();
    observer_ = observer;
    completion_ = completion;
    requests_ = xQueueCreate(32, sizeof(TxRequest));
    if (!requests_ || xTaskCreatePinnedToCore(taskEntry, "swcan-io", 4096,
            this, 9, nullptr, 0) != pdPASS) {
        if (requests_) vQueueDelete(requests_);
        requests_ = nullptr;
        started_.store(false);
        return false;
    }
    return true;
}

bool Can::SwcanService::submit(const TxRequest& request) {
    const Frame& f = request.frame;
    if (!requests_ || !ready_.load() || f.bus != Swcan::BUS ||
        !frameValid(f, true)) return false;
    return xQueueSend(requests_, &request, 0) == pdTRUE;
}

Can::SwcanService::Statistics Can::SwcanService::statistics() const {
    portENTER_CRITICAL(&mux_);
    Statistics copy = stats_;
    portEXIT_CRITICAL(&mux_);
    return copy;
}

void Can::SwcanService::taskEntry(void* context) {
    static_cast<SwcanService*>(context)->run();
    vTaskDelete(nullptr);
}

bool Can::SwcanService::startDriver() {
    preparePins();
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
        static_cast<gpio_num_t>(Swcan::UNUSED_TX_GPIO),
        static_cast<gpio_num_t>(Swcan::RX_GPIO), TWAI_MODE_NORMAL);
    g.tx_queue_len = 0;
    g.rx_queue_len = 128;
    g.alerts_enabled = ALERTS;
    const twai_timing_config_t timing{
        Swcan::BRP, Swcan::TSEG1, Swcan::TSEG2, Swcan::SJW, false};
    const twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    previousErrors_ = previousMissed_ = previousOverrun_ = 0;
    if (twai_driver_install(&g, &timing, &filter) != ESP_OK) return false;
    installed_ = true;
    gpio_reset_pin(static_cast<gpio_num_t>(Swcan::UNUSED_TX_GPIO));
    gpio_set_pull_mode(static_cast<gpio_num_t>(Swcan::UNUSED_TX_GPIO), GPIO_FLOATING);
    gpio_set_direction(static_cast<gpio_num_t>(Swcan::RX_GPIO), GPIO_MODE_INPUT);
    gpio_set_pull_mode(static_cast<gpio_num_t>(Swcan::RX_GPIO), GPIO_FLOATING);
    esp_rom_gpio_connect_in_signal(Swcan::RX_GPIO, TWAI_RX_IDX, Swcan::INVERT_RX);
    esp_rom_gpio_connect_out_signal(Swcan::TX_GPIO, TWAI_TX_IDX, Swcan::INVERT_TX, false);
    if (twai_start() != ESP_OK) { (void)stopDriver(); return false; }
    previousErrors_ = previousMissed_ = previousOverrun_ = 0;
    portENTER_CRITICAL(&mux_);
    stats_.running = true;
    if (everStarted_) ++stats_.recoveries;
    portEXIT_CRITICAL(&mux_);
    everStarted_ = true;
    ready_.store(true);
    return true;
}

void Can::SwcanService::sampleDriver() {
    if (!installed_) return;
    twai_status_info_t s{};
    if (twai_get_status_info(&s) != ESP_OK) return;
    portENTER_CRITICAL(&mux_);
    stats_.busErrors += s.bus_error_count - previousErrors_;
    stats_.rxMissed += s.rx_missed_count - previousMissed_;
    stats_.rxOverrun += s.rx_overrun_count - previousOverrun_;
    stats_.tec = s.tx_error_counter;
    stats_.rec = s.rx_error_counter;
    portEXIT_CRITICAL(&mux_);
    previousErrors_ = s.bus_error_count;
    previousMissed_ = s.rx_missed_count;
    previousOverrun_ = s.rx_overrun_count;
}

bool Can::SwcanService::stopDriver() {
    ready_.store(false);
    preparePins();
    portENTER_CRITICAL(&mux_);
    stats_.running = false;
    portEXIT_CRITICAL(&mux_);
    if (!installed_) return true;
    sampleDriver();
    twai_status_info_t s{};
    if (twai_get_status_info(&s) != ESP_OK) return false;
    if (s.state == TWAI_STATE_RUNNING && twai_stop() != ESP_OK) return false;
    // IDF preserves the software RX queue after stop; drain it before uninstall.
    // No new entries can arrive while stopped/bus-off. Capacity is 128.
    drainRx(128);
    if (twai_driver_uninstall() != ESP_OK) return false;
    installed_ = false;
    return true;
}

void Can::SwcanService::finish(UsbV2::TxResultCode code) {
    if (!pending_) return;
    pending_ = false;
    portENTER_CRITICAL(&mux_);
    if (code == UsbV2::TxResultCode::SENT) ++stats_.txOk;
    else if (code == UsbV2::TxResultCode::DELIVERY_UNKNOWN) ++stats_.txUnknown;
    else ++stats_.txFailed;
    portEXIT_CRITICAL(&mux_);
    if (completion_) completion_(active_, code);
}

void Can::SwcanService::run() {
    std::uint32_t retryAt = millis(), lastSample = millis();
    std::uint32_t halInterruptions = SwcanHal::interruptedTransmissions();
    bool driverFault = false;
    for (;;) {
        if (!ready_.load()) {
            TxRequest rejected{};
            while (xQueueReceive(requests_, &rejected, 0) == pdTRUE)
                if (completion_) completion_(rejected, UsbV2::TxResultCode::CONTROLLER_REJECTED);
            if (!driverFault && static_cast<std::int32_t>(millis() - retryAt) >= 0) {
                if (!startDriver()) {
                    portENTER_CRITICAL(&mux_); ++stats_.driverErrors; portEXIT_CRITICAL(&mux_);
                    driverFault = installed_;
                    retryAt = millis() + RETRY_MS;
                }
            }
            vTaskDelay(1);
            continue;
        }
        std::uint32_t alerts = 0;
        (void)twai_read_alerts(&alerts, 0);
        const auto interruptionsNow = SwcanHal::interruptedTransmissions();
        const bool interruptedTx = interruptionsNow != halInterruptions;
        halInterruptions = interruptionsNow;
        if (pending_ && !interruptedTx) {
            if (alerts & TWAI_ALERT_TX_SUCCESS) finish(UsbV2::TxResultCode::SENT);
            else if (alerts & TWAI_ALERT_TX_FAILED) finish(UsbV2::TxResultCode::CONTROLLER_REJECTED);
        }
        if (interruptedTx || (alerts & TWAI_ALERT_BUS_OFF) ||
            (pending_ && static_cast<std::uint32_t>(millis() - pendingSince_) >= TX_DEADLINE_MS)) {
            if (alerts & TWAI_ALERT_BUS_OFF) {
                portENTER_CRITICAL(&mux_); ++stats_.busOff; portEXIT_CRITICAL(&mux_);
            }
            finish(UsbV2::TxResultCode::DELIVERY_UNKNOWN);
            driverFault = !stopDriver();
            retryAt = millis() + RETRY_MS;
            continue;
        }
        drainRx(64);
        if (!pending_ && xQueueReceive(requests_, &active_, 0) == pdTRUE) {
            twai_message_t tx{};
            tx.identifier = active_.frame.id;
            tx.extd = (active_.frame.flags & CorsaCanProtocol::FLAG_EXTENDED) != 0;
            tx.rtr = (active_.frame.flags & CorsaCanProtocol::FLAG_RTR) != 0;
            tx.data_length_code = active_.frame.dlc;
            tx.ss = 1;
            std::copy_n(active_.frame.data.begin(), 8, tx.data);
            if (twai_transmit(&tx, 0) == ESP_OK) {
                pendingSince_ = millis();
                pending_ = true;
                portENTER_CRITICAL(&mux_); ++stats_.txAccepted; portEXIT_CRITICAL(&mux_);
            } else {
                portENTER_CRITICAL(&mux_); ++stats_.txFailed; portEXIT_CRITICAL(&mux_);
                if (completion_) completion_(active_, UsbV2::TxResultCode::CONTROLLER_REJECTED);
            }
        }
        if (static_cast<std::uint32_t>(millis() - lastSample) >= 100U) {
            sampleDriver(); lastSample = millis();
        }
        vTaskDelay(1);
    }
}

void Can::SwcanService::drainRx(unsigned limit) {
    twai_message_t m{};
    for (unsigned budget = 0; budget < limit && twai_receive(&m, 0) == ESP_OK; ++budget) {
        if (m.data_length_code > 8 || m.dlc_non_comp ||
            m.identifier > (m.extd ? 0x1FFFFFFFU : 0x7FFU)) {
            portENTER_CRITICAL(&mux_); ++stats_.invalidRx; portEXIT_CRITICAL(&mux_);
            continue;
        }
        Frame f{};
        f.bus = Swcan::BUS; f.id = m.identifier; f.dlc = m.data_length_code;
        f.flags = (m.extd ? CorsaCanProtocol::FLAG_EXTENDED : 0U) |
            (m.rtr ? CorsaCanProtocol::FLAG_RTR : 0U);
        f.timestampUs = static_cast<std::uint64_t>(esp_timer_get_time());
        f.sequence = sequence_++;
        if (!m.rtr) std::copy_n(m.data, f.dlc, f.data.begin());
        portENTER_CRITICAL(&mux_); ++stats_.received; portEXIT_CRITICAL(&mux_);
        if (observer_) observer_(f);
    }
}
