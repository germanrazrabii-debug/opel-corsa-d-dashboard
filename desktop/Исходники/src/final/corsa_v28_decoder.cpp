#include "corsa_v28_decoder.h"

#include <algorithm>
#include <cmath>

namespace
{
constexpr std::uint32_t RPM_ID = 0x0C9U;
constexpr std::uint32_t SPEED_ID = 0x3E9U;
constexpr std::uint32_t TEMPERATURE_ID = 0x4C1U;
constexpr std::uint8_t EXTENDED_FLAG = CorsaCanProtocol::FLAG_EXTENDED;
constexpr std::uint8_t RTR_FLAG = CorsaCanProtocol::FLAG_RTR;
constexpr int REQUIRED_DLC = 8;
constexpr int UI_REFRESH_INTERVAL_MS = 75;

bool plausibleRpm(double value)
{
    return value >= 0.0 && value <= 8000.0;
}

bool plausibleSpeed(double value)
{
    return value >= 0.0 && value <= 260.0;
}

bool plausibleTemperature(double value)
{
    return value >= -40.0 && value <= 130.0;
}
}

CorsaV28Decoder::CorsaV28Decoder(QObject* parent)
    : QObject(parent)
{
    coalesce_timer_ = new QTimer(this);
    coalesce_timer_->setSingleShot(true);
    coalesce_timer_->setInterval(UI_REFRESH_INTERVAL_MS);
    coalesce_timer_->setTimerType(Qt::PreciseTimer);
    connect(coalesce_timer_, &QTimer::timeout, this, &CorsaV28Decoder::flush);
}

void CorsaV28Decoder::acceptFrame(const T_RAW_CAN_Frame& frame)
{
    const auto received=frame.received_at==std::chrono::steady_clock::time_point{}
        ? std::chrono::steady_clock::now() : frame.received_at;
    const bool hs_fuel = frame.bus==0 && frame.can_id==0x460U && frame.dlc==5;
    const bool sw_fuel = frame.bus==2 && frame.can_id==0x191U && frame.dlc==3;
    if (frame.flags==0 && (hs_fuel || sw_fuel)) {
        FuelTelemetry::Sample sample;
        if (hs_fuel) {
            sample.available=(frame.data[2]&0x80U)!=0;
            sample.percent=frame.data[3]*100.0/255.0;
            pending_.can0_seen=true;
        } else {
            const unsigned raw=(static_cast<unsigned>(frame.data[1])<<8U)|frame.data[2];
            sample.available=frame.data[0]==1 && raw<=11264U;
            sample.percent=raw*100.0/11264.0;
        }
        sample.received_at=received;
        sample.generation=fuel_generations_[FuelTelemetry::indexForBus(frame.bus)];
        pending_.fuel_samples.insert(frame.bus,sample);
        pending_.latest_bus=frame.bus;dirty_=true;requestFlush();return;
    }
    // V43 named fields and the isolated door/reverse/hazard captures.
    QString extra_name;
    FreshIndicator extra;
    extra.bus=frame.bus;
    if (frame.flags==0 && frame.bus==2 && frame.can_id==0x230U && frame.dlc==7) {
        extra_name="driver_door_open";extra.value=(frame.data[2]&0x40U)!=0;extra.ttl_ms=5000;
    } else if (frame.flags==0 && frame.bus==1 && frame.can_id==0x4E8U && frame.dlc==7) {
        extra_name="reverse_enabled";extra.value=(frame.data[6]&0x04U)!=0;extra.ttl_ms=1000;
    } else if (frame.flags==0 && frame.bus==2 && frame.can_id==0x260U && frame.dlc==3) {
        extra_name="hazard_enabled";extra.value=frame.data[0]==0x1F;extra.ttl_ms=3000;
        extra.available=frame.data[0]==0x1F || frame.data[0]==0 || frame.data[0]==0x25 || frame.data[0]==0x3A;
    }
    if (!extra_name.isEmpty()) {
        extra.received_at=received;
        pending_.extra_indicators.insert(extra_name,extra);
        pending_.latest_bus=frame.bus;dirty_=true;requestFlush();return;
    }
    // Only this proven SW-CAN command is admitted; bus2 must never fall
    // through to the unrelated standard-ID powertrain decoder below.
    if (frame.bus == 2 && frame.can_id == 0x305U && frame.flags == 0 && frame.dlc == 6)
    {
        const auto mode = frame.data[2] & 0xC0U;
        pending_.lighting_mode_available = mode != 0xC0U;
        pending_.position_lights_enabled = mode == 0x40U || mode == 0x80U;
        pending_.low_beam_enabled = mode == 0x80U;
        pending_.lighting_mode_received_at = received;
        pending_.lighting_mode_updated = true;
        pending_.latest_bus = 2;
        dirty_ = true;
        requestFlush();
        return;
    }
    if (frame.bus > 1)return;
    if (frame.bus <= 1)
    {
        pending_.latest_bus = static_cast<int>(frame.bus);
        if (frame.bus == 0)
            pending_.can0_seen = true;
        else
            pending_.can1_seen = true;
    }

    // Replayed in two independent high-beam captures (three pulses each),
    // with historical Bus3 identified as current CAN0 by the laptop ID set.
    // This is the observed command, not physical bulb-health feedback.
    if (frame.bus == 0 && frame.can_id == 0x361U &&
        frame.flags == 0 && frame.dlc == 7)
    {
        pending_.high_beam_enabled = (frame.data[4] & 0x80U) != 0;
        pending_.high_beam_received_at = received;
        pending_.high_beam_updated = true;
        const auto stalk = frame.data[0] & 0xE0U;
        pending_.turn_signals_available = stalk <= 0x80U;
        pending_.left_turn_active = stalk == 0x20U || stalk == 0x60U;
        pending_.right_turn_active = stalk == 0x40U || stalk == 0x80U;
        const int mode = stalk <= 0x80U ? static_cast<int>(stalk >> 5U) : -1;
        pending_.turn_request.generation = turn_generation_;
        pending_.turn_request.mode = mode;
        pending_.turn_request.received_at = received;
        if (last_turn_received_at_ != std::chrono::steady_clock::time_point{} &&
            received-last_turn_received_at_ >= std::chrono::milliseconds(TurnRequest::FRESHNESS_MS)) {
            TurnRequest::append(pending_.turn_request.events, {{++turn_sequence_, -1, received}});
            previous_turn_mode_ = -2;
        }
        last_turn_received_at_ = received;
        if (mode != previous_turn_mode_) {
            TurnRequest::append(pending_.turn_request.events, {{++turn_sequence_, mode, received}});
            previous_turn_mode_ = mode;
        }
        pending_.turn_signals_updated = true;
        dirty_ = true;
        requestFlush();
        return;
    }

    // The V28 messages used by this dashboard are the standard 11-bit frames
    // observed on Corsa CAN (including 0x0C9).  Do not decode a 29-bit frame
    // which merely shares the same low bits, or an RTR frame with no payload.
    if ((frame.flags & (EXTENDED_FLAG | RTR_FLAG)) != 0U ||
        frame.can_id > CorsaCanProtocol::STANDARD_ID_MAX ||
        frame.dlc < REQUIRED_DLC)
        return;

    const std::uint32_t id = frame.can_id;
    if (id == RPM_ID)
    {
        if (frame.bus != 0 || frame.flags != 0 || frame.dlc != REQUIRED_DLC) return;
        const double rpm = static_cast<double>(
            motorolaUnsigned(frame.data, 1, 16));
        if (plausibleRpm(rpm))
        {
            pending_.rpm = rpm;
            pending_.rpm_available = true;
            if (rpm >= 300.0 && received > pending_.last_running_received_at) {
                pending_.last_running_received_at = received;
            }
            dirty_ = true;
        }
        else pending_.rpm_available = false;
        pending_.rpm_updated = true;
        pending_.rpm_received_at = received;
        dirty_ = true;
    }
    else if (id == SPEED_ID)
    {
        if (frame.bus != 0 || frame.flags != 0 || frame.dlc != REQUIRED_DLC) return;
        const double speed_one = static_cast<double>(
            motorolaUnsigned(frame.data, 6, 15)) / 64.0;
        const double speed_two = static_cast<double>(
            motorolaUnsigned(frame.data, 38, 15)) / 64.0;

        // V28 names both copies but does not document a canonical one.  Only
        // publish a speed when both give a plausible, agreeing result.
        if (plausibleSpeed(speed_one) && plausibleSpeed(speed_two) &&
            std::abs(speed_one - speed_two) <= 2.0)
        {
            pending_.speed_kmh = (speed_one + speed_two) / 2.0;
            pending_.speed_available = true;
        }
        else
        {
            pending_.speed_available = false;
        }
        dirty_ = true;
        pending_.speed_updated = true;
        pending_.speed_received_at = received;
    }
    else if (id == TEMPERATURE_ID)
    {
        if (frame.bus != 0 || frame.flags != 0 || frame.dlc != REQUIRED_DLC) return;
        const double temperature_one = static_cast<double>(
            motorolaUnsigned(frame.data, 23, 8)) - 40.0;
        if (plausibleTemperature(temperature_one))
        {
            // V43 named-field table confirms HS4C1 start23/8 as coolant,
            // raw byte minus40; the separate start31/8 RAW field is not used.
            pending_.temperature_celsius = temperature_one;
            pending_.temperature_available = true;
            dirty_ = true;
        }
        else pending_.temperature_available = false;
        pending_.temperature_updated = true;
        pending_.temperature_received_at = received;
        dirty_ = true;
    }

    if (dirty_)
        requestFlush();
}

void CorsaV28Decoder::flush()
{
    if (!dirty_)
        return;
    dirty_ = false;
    emit updateReady(pending_);
    pending_.high_beam_updated = false;
    pending_.turn_signals_updated = false;
    pending_.turn_request.events.clear();
    pending_.lighting_mode_updated = false;
    pending_.speed_updated = false;
    pending_.rpm_updated = false;
    pending_.temperature_updated = false;
    pending_.extra_indicators.clear();
    pending_.fuel_samples.clear();
}

void CorsaV28Decoder::invalidateSources(quint8 bus_mask)
{
    for (const int bus : {0,2}) if (bus_mask & (1U<<bus)) {
        ++fuel_generations_[FuelTelemetry::indexForBus(bus)];
        pending_.fuel_samples.remove(bus);
    }
    invalidateSpeed(bus_mask);
    invalidateIndicators(bus_mask);
    for(auto it=pending_.extra_indicators.begin();it!=pending_.extra_indicators.end();)
        if(bus_mask & (1U<<it->bus)) it=pending_.extra_indicators.erase(it); else ++it;
    if (bus_mask & 0x01) {
        pending_.rpm_updated = pending_.temperature_updated = false;
        pending_.rpm_available = pending_.temperature_available = false;
    }
}

void CorsaV28Decoder::invalidateSpeed(quint8 bus_mask)
{
    if (bus_mask & 0x01)
    {
        pending_.speed_updated = false;
        pending_.speed_available = false;
    }
}

void CorsaV28Decoder::invalidateIndicators(quint8 bus_mask)
{
    // Do not let a pre-reset coalesced sample repopulate the GUI later.
    if (bus_mask & 0x01)
    {
        pending_.high_beam_updated = false;
        pending_.turn_signals_updated = false;
        pending_.turn_request = {};
        ++turn_generation_;
        previous_turn_mode_ = -2;
        last_turn_received_at_ = {};
    }
    if (bus_mask & 0x04) pending_.lighting_mode_updated = false;
}

quint64 CorsaV28Decoder::motorolaUnsigned(
    const std::array<std::uint8_t, CorsaCanProtocol::CAN_DATA_SIZE>& data,
    int start_bit,
    int bit_length)
{
    quint64 value = 0;
    int bit = start_bit;
    for (int index = 0; index < bit_length; ++index)
    {
        const int byte_index = bit / 8;
        const int bit_index = bit % 8;
        if (byte_index < 0 ||
            byte_index >= static_cast<int>(data.size()) ||
            bit_index < 0)
            return 0;

        value = (value << 1U) |
            static_cast<quint64>((data[byte_index] >> bit_index) & 0x01U);
        bit = bit_index == 0 ? bit + 15 : bit - 1;
    }
    return value;
}

void CorsaV28Decoder::requestFlush()
{
    if (!coalesce_timer_->isActive())
        coalesce_timer_->start();
}
