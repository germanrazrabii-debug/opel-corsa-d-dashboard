#include "final/corsa_v28_decoder.h"
#include "final/vehicle_state_bridge.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QMetaObject>
#include <QTextStream>
#include <algorithm>
#include <iostream>
#include <vector>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}
void waitMs(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}
T_RAW_CAN_Frame highBeam(bool on) {
    T_RAW_CAN_Frame frame;
    frame.bus = 0; frame.can_id = 0x361; frame.dlc = 7;
    // Actual OFF/ON payloads from both independent high-beam CSV captures.
    frame.data = {0x04,0,0,0,static_cast<std::uint8_t>(on ? 0x90 : 0x10),0,0,0};
    return frame;
}
void flush(CorsaV28Decoder& decoder) {
    QMetaObject::invokeMethod(&decoder, "flush", Qt::DirectConnection);
}
bool replay(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    struct Row { quint64 time; T_RAW_CAN_Frame frame; };
    std::vector<Row> rows;
    QTextStream input(&file);
    input.readLine();
    while (!input.atEnd()) {
        const auto cols = input.readLine().split(',');
        if (cols.size() < 14 || cols[1] != "00000361" || cols[2] != "false"
            || cols[3] != "Rx" || cols[4] != "3" || cols[5] != "7") continue;
        Row row{cols[0].toULongLong(), highBeam(false)};
        for (int i = 0; i < 8; ++i) row.frame.data[i] = cols[6+i].toUInt(nullptr, 16);
        rows.push_back(row);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return a.time < b.time;
    });
    CorsaV28Decoder decoder;
    int updates = 0, rises = 0, falls = 0;
    bool last = false;
    std::vector<double> pulses;
    quint64 current_time = 0, started = 0;
    QObject::connect(&decoder, &CorsaV28Decoder::updateReady,
        [&](const V28CanUpdate& update) {
            if (!update.high_beam_updated) return;
            ++updates;
            if (update.high_beam_enabled && !last) { ++rises; started = current_time; }
            if (!update.high_beam_enabled && last) {
                ++falls; pulses.push_back((current_time - started) / 1000000.0);
            }
            last = update.high_beam_enabled;
        });
    for (const auto& row : rows) {
        current_time = row.time;
        decoder.acceptFrame(row.frame); flush(decoder);
    }
    std::cout << "REPLAY " << path.toStdString() << " frames=" << rows.size()
              << " updates=" << updates << " rises=" << rises << " falls=" << falls
              << " durations_s=";
    for (double duration : pulses) std::cout << duration << ' ';
    std::cout << '\n';
    return expect(rows.size() > 100 && updates == static_cast<int>(rows.size())
                  && rises == 3 && falls == 3 && !last
                  && std::all_of(pulses.begin(), pulses.end(), [](double d) { return d >= 2 && d <= 2.7; }),
                  "real capture reproduces three complete high-beam command pulses");
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    VehicleState state;
    VehicleStateBridge bridge(nullptr, &state);
    CorsaV28Decoder decoder;
    V28CanUpdate latest;
    int updates = 0;
    QObject::connect(&decoder, &CorsaV28Decoder::updateReady, &bridge,
                     &VehicleStateBridge::applyCanUpdate);
    QObject::connect(&decoder, &CorsaV28Decoder::updateReady,
        [&](const V28CanUpdate& update) { latest = update; if (update.high_beam_updated) ++updates; });
    auto feed = [&](const T_RAW_CAN_Frame& frame) { decoder.acceptFrame(frame); flush(decoder); };
    bool ok = true;
    feed(highBeam(false));
    ok &= expect(state.indicators().contains("high_beam_enabled")
                 && !state.indicators().value("high_beam_enabled").toBool(), "real OFF is available");
    feed(highBeam(true));
    ok &= expect(state.indicators().value("high_beam_enabled").toBool(), "observed ON payload decodes");
    for (int stalk : {0x00,0x20,0x40,0x60,0x80,0xA0,0xC0,0xE0}) {
        auto f = highBeam(true); f.data[0] = static_cast<std::uint8_t>(stalk | 0x04); feed(f);
        const auto values = state.indicators();
        const bool known = stalk <= 0x80;
        ok &= expect(values.contains("left_turn_signal") == known
                     && values.contains("right_turn_signal") == known,
                     "stalk reserved enums become unknown");
        if (known) ok &= expect(values.value("left_turn_signal").toBool() == (stalk == 0x20 || stalk == 0x60)
                               && values.value("right_turn_signal").toBool() == (stalk == 0x40 || stalk == 0x80),
                               "stalk enum 60 is left only and 80 is right only, neutral is OFF");
        ok &= expect(values.value("high_beam_enabled").toBool(), "reserved stalk does not invalidate independent high-beam command");
    }
    feed(highBeam(true));
    const int before = updates;
    for (int bus : {1,2,3}) { auto f = highBeam(false); f.bus = bus; feed(f); }
    for (int flags : {1,2,3,4,128}) { auto f = highBeam(false); f.flags = flags; feed(f); }
    for (int dlc = 0; dlc <= 9; ++dlc) {
        if (dlc == 7) continue;
        auto f = highBeam(false); f.dlc = dlc; feed(f);
    }
    auto collision = highBeam(false); collision.can_id = 0x10361; feed(collision);
    ok &= expect(updates == before && state.indicators().value("high_beam_enabled").toBool(),
                 "wrong bus, ID, flags, and every nonexact DLC cannot update the command");

    state.setIndicator("front_fog_enabled", true, 150);
    waitMs(100); feed(highBeam(true)); waitMs(160);
    ok &= expect(!state.indicators().contains("front_fog_enabled"), "column source cannot refresh unrelated fog signal");
    waitMs(300);
    ok &= expect(state.indicators().contains("high_beam_enabled"), "repeated ON renews high-beam freshness");
    waitMs(160);
    ok &= expect(!state.indicators().contains("high_beam_enabled")
                 && !state.indicators().contains("left_turn_signal")
                 && !state.indicators().contains("right_turn_signal"),
                 "column commands become unknown after 500ms silence");

    feed(highBeam(true)); waitMs(300);
    T_RAW_CAN_Frame rpm; rpm.bus = 0; rpm.can_id = 0x0C9; rpm.dlc = 8;
    rpm.data = {0x80,0x29,0xD7,0,0xFF,0x50,0,0}; feed(rpm);
    ok &= expect(!latest.high_beam_updated, "RPM update carries no high-beam freshness sample");
    // Allow the 50ms expiry sweep and event-loop scheduling margin, while
    // staying well before an incorrect 500ms renewal at the RPM arrival.
    waitMs(350);
    ok &= expect(!state.indicators().contains("high_beam_enabled"), "unrelated RPM aggregate does not refresh high-beam");
    feed(highBeam(true));
    auto stale = latest;
    stale.high_beam_received_at = std::chrono::steady_clock::now() - std::chrono::milliseconds(600);
    bridge.applyCanUpdate(stale);
    ok &= expect(!state.indicators().contains("high_beam_enabled"), "delayed GUI delivery cannot revive an expired sample");

    decoder.acceptFrame(highBeam(true));
    decoder.invalidateIndicators(); state.invalidateIndicators(); flush(decoder);
    ok &= expect(state.indicators().isEmpty(), "session reset cancels pre-reset pending sample");
    for (int i = 1; i < argc; ++i) ok &= replay(app.arguments()[i]);
    return ok ? 0 : 1;
}
