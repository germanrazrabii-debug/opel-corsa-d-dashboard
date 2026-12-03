#pragma once

#include "../can/can_types.h"
#include "fuel_sample.h"
#include "turn_request.h"

#include <QObject>
#include <QTimer>
#include <chrono>
#include <QMap>

struct FreshIndicator
{
    bool value = false;
    bool available = true;
    int ttl_ms = 0;
    quint8 bus = 0;
    std::chrono::steady_clock::time_point received_at{};
};

// A deliberately small, explicit decoder for the signals that V28 describes
// well enough for the current dashboard.  It is not a generic DBC engine.
struct V28CanUpdate
{
    QMap<QString,FreshIndicator> extra_indicators;
    QMap<int,FuelTelemetry::Sample> fuel_samples;
    bool rpm_available = false;
    double rpm = 0.0;
    bool rpm_updated = false;
    std::chrono::steady_clock::time_point rpm_received_at{};
    // Historical accepted RPM >=300 evidence, retained across source loss.
    // Gauge freshness is separate; coalescing must not hide a running sample.
    std::chrono::steady_clock::time_point last_running_received_at{};
    bool speed_available = false;
    double speed_kmh = 0.0;
    bool speed_updated = false;
    std::chrono::steady_clock::time_point speed_received_at{};
    bool temperature_available = false;
    double temperature_celsius = 0.0;
    bool temperature_updated = false;
    std::chrono::steady_clock::time_point temperature_received_at{};
    bool can0_seen = false;
    bool can1_seen = false;
    int latest_bus = -1;
    // This marker is consumed at flush; unrelated frames cannot refresh it.
    bool high_beam_updated = false;
    bool high_beam_enabled = false;
    std::chrono::steady_clock::time_point high_beam_received_at{};
    bool turn_signals_updated = false;
    bool turn_signals_available = false;
    bool left_turn_active = false;
    bool right_turn_active = false;
    TurnRequest::Sample turn_request;
    bool lighting_mode_updated = false;
    bool lighting_mode_available = false;
    bool position_lights_enabled = false;
    bool low_beam_enabled = false;
    std::chrono::steady_clock::time_point lighting_mode_received_at{};
};

Q_DECLARE_METATYPE(V28CanUpdate)

class CorsaV28Decoder final : public QObject
{
    Q_OBJECT

public:
    explicit CorsaV28Decoder(QObject* parent = nullptr);
    // Observed command cadence ~100ms; five missed periods become unknown.
    static constexpr int HIGH_BEAM_FRESHNESS_MS = 500;
    static constexpr int LIGHTING_MODE_FRESHNESS_MS = 5000;
    // New capture: median ~100ms, largest internal gap 526.578ms.
    static constexpr int SPEED_FRESHNESS_MS = 1000;
    static constexpr int RPM_FRESHNESS_MS = 1000;
    static constexpr int TEMPERATURE_FRESHNESS_MS = 2000;

public slots:
    void acceptFrame(const T_RAW_CAN_Frame& frame);
    void invalidateIndicators(quint8 bus_mask = 0xFF);
    void invalidateSpeed(quint8 bus_mask = 0xFF);
    void invalidateSources(quint8 bus_mask = 0xFF);

signals:
    void updateReady(const V28CanUpdate& update);

private slots:
    void flush();

private:
    static quint64 motorolaUnsigned(
        const std::array<std::uint8_t, CorsaCanProtocol::CAN_DATA_SIZE>& data,
        int start_bit,
        int bit_length);
    void requestFlush();

    // This must be a QObject child rather than a value member.  The decoder
    // runs in the network thread, so the timer has to follow it when the
    // decoder is moved there.
    QTimer* coalesce_timer_ = nullptr;
    V28CanUpdate pending_;
    bool dirty_ = false;
    std::array<quint64,2> fuel_generations_{};
    quint64 turn_generation_ = 0;
    quint64 turn_sequence_ = 0;
    int previous_turn_mode_ = -2;
    std::chrono::steady_clock::time_point last_turn_received_at_{};
};
