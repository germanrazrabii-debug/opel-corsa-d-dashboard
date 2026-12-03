#include "final/corsa_v28_decoder.h"
#include "final/log_service.h"
#include "final/vehicle_state.h"
#include "final/vehicle_state_bridge.h"
#include "protocol/stream_parser.h"
#include "state/state_store.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>

namespace
{
T_Packet makeLogPacket(std::uint16_t id, const std::string& text)
{
    T_Packet packet;
    packet.id = id;
    packet.value.assign(text.begin(), text.end());
    return packet;
}

bool expect(bool condition, const char* message)
{
    if (condition)
        return true;
    std::cerr << "FAIL: " << message << '\n';
    return false;
}

void writeMotorola(
    std::array<std::uint8_t, CorsaCanProtocol::CAN_DATA_SIZE>& data,
    int start_bit,
    int bit_length,
    quint64 value)
{
    int bit = start_bit;
    for (int index = 0; index < bit_length; ++index)
    {
        const int byte_index = bit / 8;
        const int bit_index = bit % 8;
        const quint64 source_bit =
            (value >> (bit_length - index - 1)) & 0x01U;
        const auto mask = static_cast<std::uint8_t>(1U << bit_index);
        if (source_bit != 0)
            data[byte_index] |= mask;
        else
            data[byte_index] &= static_cast<std::uint8_t>(~mask);
        bit = bit_index == 0 ? bit + 15 : bit - 1;
    }
}

T_RAW_CAN_Frame makeStandardFrame(std::uint32_t id, std::uint8_t bus)
{
    T_RAW_CAN_Frame frame;
    frame.bus = bus;
    frame.dlc = 8;
    frame.can_id = id;
    return frame;
}

V28CanUpdate decodeSingleFrame(
    const T_RAW_CAN_Frame& frame,
    bool& emitted)
{
    CorsaV28Decoder decoder;
    V28CanUpdate decoded;
    QEventLoop loop;
    emitted = false;
    QObject::connect(
        &decoder,
        &CorsaV28Decoder::updateReady,
        &loop,
        [&decoded,&emitted,&loop](const V28CanUpdate& update)
        {
            decoded = update;
            emitted = true;
            loop.quit();
        });
    decoder.acceptFrame(frame);
    QTimer::singleShot(500, &loop, &QEventLoop::quit);
    loop.exec();
    return decoded;
}
}

int main(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);
    LogService service;

    service.acceptPacket(
        T_CLIENT::CAN,
        makeLogPacket(TelemetryIds::INFO_LOG, "CAN ready"),
        1000);
    service.acceptPacket(
        T_CLIENT::CAN,
        makeLogPacket(TelemetryIds::CRITICAL_LOG, "bus offline"),
        2000);
    service.acceptPacket(
        T_CLIENT::Multimedia,
        makeLogPacket(TelemetryIds::ERROR_LOG, "must be ignored"),
        3000);

    bool passed = true;
    passed &= expect(service.rowCount() == 2,
                     "only CAN log packets enter the central history");
    passed &= expect(service.errorCount() == 1,
                     "critical records are counted as errors");
    const QModelIndex last = service.index(1, 0);
    passed &= expect(
        service.data(last, LogService::TextRole).toString() ==
            QStringLiteral("bus offline"),
        "the log text is available through the QML model role");
    passed &= expect(
        service.data(last, LogService::ErrorRole).toBool(),
        "critical records are marked for an error-only UI");

    CorsaV28Decoder decoder;
    V28CanUpdate decoded;
    bool decoder_emitted = false;
    QEventLoop decoder_loop;
    QObject::connect(
        &decoder,
        &CorsaV28Decoder::updateReady,
        &application,
        [&decoded,&decoder_emitted,&decoder_loop](const V28CanUpdate& update)
        {
            decoded = update;
            decoder_emitted = true;
            decoder_loop.quit();
        });

    // This is an observed standard 0x0C9 payload from the accepted RAW CAN
    // capture.  The selected Motorola signal is 2677 RPM.
    T_RAW_CAN_Frame rpm_frame = makeStandardFrame(0x0C9U, 0);
    rpm_frame.data = {0x80U,0x29U,0xD7U,0x00U,
                      0xFFU,0x50U,0x00U,0x00U};
    auto swcan_collision = rpm_frame;
    swcan_collision.bus = 2;
    bool swcan_emitted = false;
    decodeSingleFrame(swcan_collision,swcan_emitted);
    passed &= expect(!swcan_emitted,
        "SWCAN ID collision must not change the existing dashboard");
    decoder.acceptFrame(rpm_frame);

    T_RAW_CAN_Frame speed_frame = makeStandardFrame(0x3E9U, 0);
    writeMotorola(speed_frame.data, 6, 15, 4352);
    writeMotorola(speed_frame.data, 38, 15, 4352);
    speed_frame.data[0] |= 0x80U;
    speed_frame.data[4] |= 0x80U;
    decoder.acceptFrame(speed_frame);

    T_RAW_CAN_Frame temperature_frame = makeStandardFrame(0x4C1U, 0);
    writeMotorola(temperature_frame.data, 23, 8, 132);
    decoder.acceptFrame(temperature_frame);
    decoder.acceptFrame(makeStandardFrame(0x100U, 1));

    QTimer::singleShot(500, &decoder_loop, &QEventLoop::quit);
    decoder_loop.exec();
    passed &= expect(decoder_emitted,
                     "selected V28 signals are coalesced into one update");
    passed &= expect(decoded.rpm_available &&
                         std::abs(decoded.rpm - 2677.0) < 0.001,
                     "observed standard V28 RPM reaches the selected decoder");
    passed &= expect(decoded.speed_available &&
                         std::abs(decoded.speed_kmh - 68.0) < 0.001,
                     "15-bit V28 speed ignores the high validity bits");
    passed &= expect(decoded.temperature_available &&
                         std::abs(decoded.temperature_celsius - 92.0) < 0.001,
                     "V28 temperature is decoded with its documented offset");
    passed &= expect(decoded.can0_seen && decoded.can1_seen,
                     "the selected decoder retains CAN0/CAN1 distinction");

    T_RAW_CAN_Frame stopped_speed = makeStandardFrame(0x3E9U, 0);
    bool stopped_emitted = false;
    const V28CanUpdate stopped =
        decodeSingleFrame(stopped_speed, stopped_emitted);
    passed &= expect(stopped_emitted && stopped.speed_available &&
                         std::abs(stopped.speed_kmh) < 0.001,
                     "zero V28 speed remains an available standstill");

    T_RAW_CAN_Frame disagreeing_speed = makeStandardFrame(0x3E9U, 0);
    writeMotorola(disagreeing_speed.data, 6, 15, 4352);
    writeMotorola(disagreeing_speed.data, 38, 15, 4544);
    bool disagreement_emitted = false;
    const V28CanUpdate disagreement =
        decodeSingleFrame(disagreeing_speed, disagreement_emitted);
    passed &= expect(disagreement_emitted &&
                         !disagreement.speed_available,
                     "speed fields differing by more than 2 km/h stay unavailable");

    VehicleState vehicle_state;
    vehicle_state.setMediaArtwork(QStringLiteral("data:image/png;base64,AA=="));
    passed &= expect(vehicle_state.mediaArtwork().startsWith(QStringLiteral("data:image/png")),
                     "artwork reaches the QML-facing vehicle state");
    vehicle_state.setMediaArtwork({});
    passed &= expect(vehicle_state.mediaArtwork().isEmpty(),
                     "artwork fallback clears to QML placeholder");
    VehicleStateBridge vehicle_state_bridge(nullptr,&vehicle_state);
    vehicle_state_bridge.applyCanUpdate(decoded);
    passed &= expect(vehicle_state.rpmAvailable() &&
                         std::abs(vehicle_state.rpm() - 2677.0) < 0.001,
                     "decoded RPM reaches the QML-facing vehicle state");

    STATE_Store fuel_store;
    VehicleState fuel_vehicle_state;
    VehicleStateBridge fuel_bridge(&fuel_store,&fuel_vehicle_state);
    T_Packet fuel_packet;
    fuel_packet.id = TelemetryIds::FUEL_LEVEL_PERCENT;
    fuel_packet.value = {57U};
    passed &= expect(
        fuel_store.update(T_CLIENT::CAN,fuel_packet),
        "valid fuel percent updates CAN state");
    fuel_bridge.syncFromCore();
    passed &= expect(!fuel_vehicle_state.fuelAvailable(),
        "legacy Core percent is not a third V46 fuel source");
    fuel_vehicle_state.applyFuelSample(0,{20,true,std::chrono::steady_clock::now(),0});
    const int before_refresh = fuel_vehicle_state.fuelRemainingMs();
    QEventLoop fuel_loop;
    QTimer::singleShot(120,&fuel_loop,&QEventLoop::quit);fuel_loop.exec();
    fuel_bridge.syncFromCore();
    passed &= expect(fuel_vehicle_state.fuelPercent()==20 && fuel_vehicle_state.fuelRemainingMs() < before_refresh-80,
        "unrelated Core refresh cannot renew fuel sample age");
    fuel_vehicle_state.invalidateSources(1);
    fuel_bridge.syncFromCore();
    passed &= expect(!fuel_vehicle_state.fuelAvailable(),"consumed fuel sample cannot revive after session invalidation");

    QByteArray invalid_fuel;
    invalid_fuel.append(static_cast<char>(0x5D));
    invalid_fuel.append(static_cast<char>(0x00));
    invalid_fuel.append(static_cast<char>(0x01));
    invalid_fuel.append(static_cast<char>(0x00));
    invalid_fuel.append(static_cast<char>(101));
    std::vector<T_Packet> parsed_packets;
    QString parse_error;
    passed &= expect(
        !PACKET_STREAM::extract(
            invalid_fuel,parsed_packets,parse_error),
        "out-of-range fuel telemetry is rejected at TCP ingress");

    return passed ? 0 : 1;
}
