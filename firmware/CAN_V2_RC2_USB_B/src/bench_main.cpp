#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/twai.h>
#include <esp_rom_gpio.h>
#include <soc/gpio_sig_map.h>
#include <cstring>
#include "bench_frames.h"

namespace {
constexpr gpio_num_t kRx = GPIO_NUM_18;
constexpr gpio_num_t kTx = GPIO_NUM_19;
// IDF4 requires a TX pad even for a monitor. Keep GPIO22 PHYSICALLY UNUSED.
// Driver installation only configures this spare pad, never GPIO19 normally.
constexpr gpio_num_t kSpareTx = GPIO_NUM_22;
constexpr std::uint32_t kBadAlerts = TWAI_ALERT_BUS_ERROR | TWAI_ALERT_TX_FAILED |
    TWAI_ALERT_RX_QUEUE_FULL | TWAI_ALERT_RX_FIFO_OVERRUN | TWAI_ALERT_ERR_PASS |
    TWAI_ALERT_BUS_OFF | TWAI_ALERT_ARB_LOST;
enum class Mode { Idle, Listen, Bench };
Mode mode = Mode::Idle;
bool installed = false;
bool pending = false;
bool finishing = false;
unsigned checked = 0;
std::uint32_t sentAt = 0, nextAt = 0, finishAt = 0, heartbeatAt = 0;
std::uint32_t rxFrames = 0;
std::uint32_t runId = 0;
char runToken[17] = "manual";
Bench::Frame expected;
char command[80]{};
unsigned commandLength = 0;
bool overflow = false;

const char* modeName() {
    return mode == Mode::Bench ? "bench" : mode == Mode::Listen ? "listen" : "idle";
}
void event(const char* name, const char* detail) {
    Serial.printf("{\"ms\":%lu,\"run\":%lu,\"token\":\"%s\",\"event\":\"%s\",\"detail\":\"%s\"}\n",
                  static_cast<unsigned long>(millis()), static_cast<unsigned long>(runId), runToken, name, detail);
}
void txRecessive() {
    // TLE TXD has a 5V pullup. NPN is OFF for GPIO19=LOW => recessive.
    // Set output latch BEFORE disconnecting an inverted peripheral output.
    gpio_set_level(kTx, 0);
    esp_rom_gpio_pad_select_gpio(kTx);
    esp_rom_gpio_connect_out_signal(kTx, SIG_GPIO_OUT_IDX, false, false);
    gpio_set_direction(kTx, GPIO_MODE_OUTPUT);
    gpio_set_pull_mode(kTx, GPIO_FLOATING);
}
bool stopDriver() {
    txRecessive();
    // Fail closed even if a driver teardown API returns an error.
    mode = Mode::Idle;
    pending = finishing = false;
    if (installed) {
        twai_status_info_t s{};
        const esp_err_t status = twai_get_status_info(&s);
        if (status != ESP_OK) {
            event("DRIVER_ERROR", "cannot read state; TX detached; reboot required");
            return false;
        }
        if (s.state == TWAI_STATE_RUNNING) {
            if (twai_stop() != ESP_OK) {
                event("DRIVER_ERROR", "cannot stop; TX detached; reboot required");
                return false;
            }
        }
        if (twai_driver_uninstall() != ESP_OK) {
            event("DRIVER_ERROR", "cannot uninstall; TX detached; reboot required");
            return false;
        }
        installed = false;
    }
    return true;
}
void status() {
    twai_status_info_t s{};
    const bool good = installed && twai_get_status_info(&s) == ESP_OK;
    Serial.printf("{\"ms\":%lu,\"run\":%lu,\"event\":\"STATUS\",\"firmware\":\"TLE6255_BENCH_20261031\",\"mode\":\"%s\","
                  "\"rx_pin\":%d,\"driver_ok\":%s,\"frames\":%lu,\"matched\":%u,"
                  "\"tec\":%lu,\"rec\":%lu,\"bus_errors\":%lu,\"tx_failed\":%lu,"
                  "\"rx_missed\":%lu,\"rx_overrun\":%lu}\n",
        static_cast<unsigned long>(millis()), static_cast<unsigned long>(runId), modeName(), gpio_get_level(kRx),
        good ? "true" : "false", static_cast<unsigned long>(rxFrames), checked,
        static_cast<unsigned long>(s.tx_error_counter), static_cast<unsigned long>(s.rx_error_counter),
        static_cast<unsigned long>(s.bus_error_count), static_cast<unsigned long>(s.tx_failed_count),
        static_cast<unsigned long>(s.rx_missed_count), static_cast<unsigned long>(s.rx_overrun_count));
}
bool startDriver(bool bench) {
    if (!stopDriver()) return false;
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(kSpareTx, kRx,
        bench ? TWAI_MODE_NO_ACK : TWAI_MODE_LISTEN_ONLY);
    g.tx_queue_len = bench ? 1 : 0;
    g.rx_queue_len = 32;
    g.alerts_enabled = kBadAlerts | TWAI_ALERT_TX_SUCCESS;
    const twai_timing_config_t timing{120, 15, 4, 3, false}; // 80MHz /120 /20 = 33333.333
    const twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    const esp_err_t result = twai_driver_install(&g, &timing, &filter);
    if (result != ESP_OK) {
        event("DRIVER_ERROR", esp_err_to_name(result));
        return false;
    }
    installed = true;
    // Remove spare output and explicitly route external direct RX, no inversion.
    gpio_reset_pin(kSpareTx);
    gpio_set_pull_mode(kSpareTx, GPIO_FLOATING);
    gpio_set_direction(kRx, GPIO_MODE_INPUT);
    gpio_set_pull_mode(kRx, GPIO_FLOATING);
    esp_rom_gpio_connect_in_signal(kRx, TWAI_RX_IDX, false);
    if (bench) {
        // TWAI dominant=LOW, but our NPN needs GPIO=HIGH. Invert TX matrix only.
        esp_rom_gpio_connect_out_signal(kTx, TWAI_TX_IDX, true, false);
    }
    const esp_err_t started = twai_start();
    if (started != ESP_OK) {
        event("DRIVER_ERROR", esp_err_to_name(started));
        stopDriver();
        return false;
    }
    mode = bench ? Mode::Bench : Mode::Listen;
    event(bench ? "BENCH_STARTED" : "LISTEN_STARTED", "33333.333bps RX18 direct TX19 inverted");
    return true;
}
bool physicalEcho() {
    // Only called by explicit 'bench', with driver stopped and bus off-car.
    if (!stopDriver()) return false;
    delayMicroseconds(200);
    if (gpio_get_level(kRx) != 1) {
        event("PHYSICAL_ECHO_FAIL", "RX18 not HIGH while idle; check supply, RX, ground");
        return false;
    }
    for (unsigned i = 0; i < 8; ++i) {
        gpio_set_level(kTx, 1);
        delayMicroseconds(200);
        const int dominant = gpio_get_level(kRx);
        gpio_set_level(kTx, 0);
        delayMicroseconds(200);
        const int recessive = gpio_get_level(kRx);
        if (dominant != 0 || recessive != 1) {
            event("PHYSICAL_ECHO_FAIL", "expected GPIO19 HIGH->RX LOW; GPIO19 LOW->RX HIGH");
            return false;
        }
    }
    event("PHYSICAL_ECHO_PASS", "8 external dominant/recessive pairs matched; not a voltage measurement");
    return true;
}
void benchFail(const char* reason) {
    txRecessive();
    event("BENCH_FAIL", reason);
    status();
    stopDriver();
}
Bench::Frame convert(const twai_message_t& m) {
    Bench::Frame f;
    f.id = m.identifier; f.dlc = m.data_length_code; f.extended = m.extd; f.rtr = m.rtr;
    for (unsigned i = 0; i < 8; ++i) f.data[i] = m.data[i];
    return f;
}
void printFrame(const twai_message_t& m, const char* name) {
    Serial.printf("{\"ms\":%lu,\"run\":%lu,\"event\":\"%s\",\"id\":%lu,\"ext\":%u,\"rtr\":%u,\"dlc\":%u,\"data\":\"",
        static_cast<unsigned long>(millis()), static_cast<unsigned long>(runId), name, static_cast<unsigned long>(m.identifier),
        static_cast<unsigned>(m.extd), static_cast<unsigned>(m.rtr), static_cast<unsigned>(m.data_length_code));
    if (!m.rtr) for (unsigned i = 0; i < m.data_length_code && i < 8; ++i) Serial.printf("%02X", m.data[i]);
    Serial.println("\"}");
}
void pollDriver() {
    if (!installed) return;
    std::uint32_t alerts = 0;
    twai_read_alerts(&alerts, 0);
    if (alerts & kBadAlerts) {
        Serial.printf("{\"event\":\"TWAI_ALERT\",\"mask\":%lu}\n", static_cast<unsigned long>(alerts));
        if (mode == Mode::Bench) { benchFail("TWAI error/arbitration/overflow"); return; }
    }
    twai_message_t m{};
    for (unsigned budget = 0; budget < 32 && twai_receive(&m, 0) == ESP_OK; ++budget) {
        ++rxFrames;
        if (mode == Mode::Bench) {
            if (!pending || !Bench::matches(expected, convert(m))) {
                benchFail("unexpected/duplicate frame or content mismatch"); return;
            }
            pending = false;
            ++checked;
            nextAt = millis() + 10;
            printFrame(m, "MATCH");
            if (checked == Bench::kCount) { finishing = true; finishAt = millis() + 10; }
        } else { printFrame(m, "RX"); }
    }
    if (mode != Mode::Bench) return;
    const std::uint32_t now = millis();
    if (pending && static_cast<std::uint32_t>(now - sentAt) >= 150) {
        benchFail("self reception timeout"); return;
    }
    if (finishing && static_cast<std::int32_t>(now - finishAt) >= 0) {
        twai_status_info_t s{};
        if (twai_get_status_info(&s) != ESP_OK || s.state != TWAI_STATE_RUNNING ||
            s.msgs_to_tx || s.msgs_to_rx || s.tx_error_counter || s.rx_error_counter ||
            s.tx_failed_count || s.rx_missed_count || s.rx_overrun_count || s.bus_error_count || s.arb_lost_count) {
            benchFail("nonzero counters or unfinished TX/RX"); return;
        }
        event("BENCH_PASS", "64/64 exact self-received frames; external echo passed; not vehicle validation");
        status();
        stopDriver();
        return;
    }
    if (!finishing && !pending && static_cast<std::int32_t>(now - nextAt) >= 0) {
        expected = Bench::pattern(checked);
        twai_message_t tx{};
        tx.identifier = expected.id; tx.data_length_code = expected.dlc;
        tx.extd = expected.extended; tx.rtr = expected.rtr; tx.ss = 1; tx.self = 1;
        for (unsigned i = 0; i < 8; ++i) tx.data[i] = expected.data[i];
        const esp_err_t e = twai_transmit(&tx, 0);
        if (e != ESP_OK) { benchFail(esp_err_to_name(e)); return; }
        pending = true; sentAt = now;
    }
}
void execute(const char* cmd) {
    if (std::strcmp(cmd, "stop") == 0 || std::strcmp(cmd, "idle") == 0) {
        if (stopDriver()) event("IDLE", "TX19 LOW; no automatic transmissions");
    } else if (std::strcmp(cmd, "status") == 0 || std::strcmp(cmd, "pins") == 0) {
        status();
    } else if (std::strcmp(cmd, "listen") == 0) {
        startDriver(false);
    } else if (std::strcmp(cmd, "bench") == 0 || std::strncmp(cmd, "bench ", 6) == 0) {
        if (cmd[5] == ' ') {
            if (std::strlen(cmd + 6) != 16) { event("COMMAND_ERROR", "bench token must be 16 hex characters"); return; }
            for (unsigned i = 6; i < 22; ++i) {
                const char c = cmd[i];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                    event("COMMAND_ERROR", "bench token must be lowercase hexadecimal"); return;
                }
            }
            std::memcpy(runToken, cmd + 6, 16); runToken[16] = '\0';
        } else { std::strcpy(runToken, "manual"); }
        ++runId;
        event("BENCH_REQUEST", "off-car only; 8 short pulses then 64 CAN frames");
        checked = 0;
        if (physicalEcho() && startDriver(true)) nextAt = millis() + 10;
    } else if (std::strcmp(cmd, "help") == 0) {
        event("HELP", "status | pins | listen | bench (OFF-CAR ONLY) | stop | help");
    } else { event("COMMAND_ERROR", "unknown exact command; use help"); }
}
void readCommands() {
    while (Serial.available()) {
        const char c = static_cast<char>(Serial.read());
        if (c == '\r') continue;
        if (c == '\n') {
            if (overflow) event("COMMAND_ERROR", "line too long; discarded");
            else if (commandLength) { command[commandLength] = '\0'; execute(command); }
            commandLength = 0; overflow = false;
        } else if (!overflow) {
            if (c < 32 || c > 126 || commandLength + 1 >= sizeof(command)) overflow = true;
            else command[commandLength++] = c;
        }
    }
}
}

void setup() {
    // First application action is a physical recessive output; external R5 also
    // keeps the NPN off before firmware executes (during reset/bootloader).
    txRecessive();
    gpio_set_direction(kRx, GPIO_MODE_INPUT);
    gpio_set_pull_mode(kRx, GPIO_FLOATING);
    Serial.begin(115200);
    Serial.printf("\n{\"event\":\"BOOT\",\"firmware\":\"TLE6255_BENCH_20261031\","
                  "\"mac\":\"%012llX\",\"sdk\":\"%s\",\"rx_gpio\":18,\"tx_gpio\":19,\"spare_unused\":22}\n",
                  static_cast<unsigned long long>(ESP.getEfuseMac()), ESP.getSdkVersion());
    event("READY", "idle, no TX; GPIO22 must be unconnected; bench only off-car");
}
void loop() {
    readCommands();
    pollDriver();
    if (millis() - heartbeatAt >= 1000) { heartbeatAt = millis(); status(); }
    delay(1);
}


