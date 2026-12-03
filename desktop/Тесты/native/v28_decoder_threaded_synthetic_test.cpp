#include "final/corsa_v28_decoder.h"
#include "final/vehicle_state.h"
#include "final/vehicle_state_bridge.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QMetaObject>
#include <QThread>
#include <QTimer>

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>

namespace
{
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
}

int main(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);
    qRegisterMetaType<V28CanUpdate>();

    VehicleState vehicle_state;
    VehicleStateBridge bridge(nullptr, &vehicle_state);
    auto* decoder = new CorsaV28Decoder;
    QThread network_thread;
    QEventLoop result_loop;

    QObject::connect(
        &network_thread,
        &QThread::finished,
        decoder,
        &QObject::deleteLater);

    int update_count = 0;
    bool rpm_changed_in_main_thread = false;
    bool delivered = false;
    bool passed = true;

    QObject::connect(
        decoder,
        &CorsaV28Decoder::updateReady,
        &bridge,
        &VehicleStateBridge::applyCanUpdate,
        Qt::QueuedConnection);
    QObject::connect(
        decoder,
        &CorsaV28Decoder::updateReady,
        &application,
        [&update_count](const V28CanUpdate&) { ++update_count; },
        Qt::QueuedConnection);
    QObject::connect(
        &vehicle_state,
        &VehicleState::rpmChanged,
        &application,
        [&application, &rpm_changed_in_main_thread]()
        {
            rpm_changed_in_main_thread =
                QThread::currentThread() == application.thread();
        });
    QObject::connect(
        &vehicle_state,
        &VehicleState::rpmAvailableChanged,
        &application,
        [&vehicle_state, &delivered, &result_loop]()
        {
            if (vehicle_state.rpmAvailable())
            {
                delivered = true;
                result_loop.quit();
            }
        });

    decoder->moveToThread(&network_thread);
    network_thread.start();

    T_RAW_CAN_Frame first_rpm = makeStandardFrame(0x0C9U, 0);
    first_rpm.data = {0x80U, 0x15U, 0x81U, 0x00U,
                      0x1CU, 0x50U, 0x00U, 0x00U};
    T_RAW_CAN_Frame latest_rpm = makeStandardFrame(0x0C9U, 0);
    latest_rpm.data = {0x80U, 0x29U, 0xD7U, 0x00U,
                       0xFFU, 0x50U, 0x00U, 0x00U};
    T_RAW_CAN_Frame speed = makeStandardFrame(0x3E9U, 0);
    writeMotorola(speed.data, 6, 15, 4352);
    writeMotorola(speed.data, 38, 15, 4352);
    speed.data[0] |= 0x80U;
    speed.data[4] |= 0x80U;
    T_RAW_CAN_Frame temperature = makeStandardFrame(0x4C1U, 0);
    writeMotorola(temperature.data, 23, 8, 132);

    const bool invocation_queued = QMetaObject::invokeMethod(
        decoder,
        [decoder, first_rpm, latest_rpm, speed, temperature]()
        {
            decoder->acceptFrame(first_rpm);
            decoder->acceptFrame(latest_rpm);
            decoder->acceptFrame(speed);
            decoder->acceptFrame(temperature);
            decoder->acceptFrame(makeStandardFrame(0x100U, 1));
        },
        Qt::QueuedConnection);
    passed &= expect(invocation_queued,
                     "the CAN burst can be queued to the network thread");

    QTimer::singleShot(1000, &result_loop, &QEventLoop::quit);
    result_loop.exec();

    passed &= expect(delivered,
                     "a network-thread CAN burst reaches the GUI state");
    passed &= expect(rpm_changed_in_main_thread,
                     "the QML-facing state changes in the GUI thread");
    passed &= expect(std::abs(vehicle_state.rpm() - 2677.0) < 0.001,
                     "the coalesced update keeps the latest RPM");
    passed &= expect(vehicle_state.speedAvailable() &&
                         std::abs(vehicle_state.speedKmh() - 68.0) < 0.001,
                     "the queued update carries 15-bit decoded speed");
    passed &= expect(vehicle_state.temperatureAvailable() &&
                         std::abs(vehicle_state.temperatureCelsius() - 92.0) < 0.001,
                     "the queued update carries decoded temperature");
    passed &= expect(vehicle_state.can0Active() && vehicle_state.can1Active(),
                     "the queued update preserves both CAN bus indicators");

    QEventLoop quiet_loop;
    QTimer::singleShot(200, &quiet_loop, &QEventLoop::quit);
    quiet_loop.exec();
    passed &= expect(update_count == 1,
                     "one CAN burst produces one coalesced UI update");

    network_thread.quit();
    network_thread.wait();

    return passed ? 0 : 1;
}
