#include "vehicle_state.h"
#include "presentation_clock.h"
#include <cmath>

VehicleState::VehicleState(QObject* parent)
    : QObject(parent)
{
    ipc_status_.options.enabled=false;
    indicator_clock_.start();
    fuel_expiry_timer_ = new QTimer(this);
    fuel_expiry_timer_->setSingleShot(true);
    fuel_expiry_timer_->setTimerType(Qt::PreciseTimer);
    connect(fuel_expiry_timer_, &QTimer::timeout, this, &VehicleState::selectFuel);
    rpm_expiry_timer_ = new QTimer(this);
    temperature_expiry_timer_ = new QTimer(this);
    for (auto* timer : {rpm_expiry_timer_, temperature_expiry_timer_}) {
        timer->setSingleShot(true);
        timer->setTimerType(Qt::PreciseTimer);
    }
    connect(rpm_expiry_timer_, &QTimer::timeout, this, [this] { setRpm(rpm_,false,0); });
    connect(temperature_expiry_timer_, &QTimer::timeout, this,
        [this] { setTemperatureCelsius(temperature_celsius_,false,0); });
    speed_expiry_timer_ = new QTimer(this);
    speed_expiry_timer_->setSingleShot(true);
    speed_expiry_timer_->setTimerType(Qt::PreciseTimer);
    connect(speed_expiry_timer_, &QTimer::timeout, this, [this] { invalidateSpeed(); });
    indicator_expiry_timer_ = new QTimer(this);
    indicator_expiry_timer_->setInterval(50);
    connect(indicator_expiry_timer_, &QTimer::timeout,
            this, &VehicleState::expireIndicators);
}

void VehicleState::setIpcStatus(const IpcRead::Snapshot& value){
    if(value.generation<ipc_status_.generation||(value.generation==ipc_status_.generation&&value.revision<ipc_status_.revision))return;
    ipc_status_=value;
}

void VehicleState::applyTurnRequest(const TurnRequest::Sample& sample) {
    if (sample.generation != turn_request_.generation || sample.received_at <= turn_request_.received_at) return;
    turn_request_.mode = sample.mode;
    turn_request_.received_at = sample.received_at;
    for (const auto& event : sample.events)
        if (turn_request_.events.isEmpty() || event.sequence > turn_request_.events.last().sequence)
            TurnRequest::append(turn_request_.events, {event});
}

void VehicleState::recordEngineActivity(std::chrono::steady_clock::time_point received) {
    const auto now = std::chrono::steady_clock::now();
    if (received <= last_running_received_at_ || received > now) return;
    last_running_received_at_ = received;
    const double age = std::chrono::duration<double,std::milli>(now-received).count();
    // Convert the original receipt once; repeated snapshots keep an identical
    // proof timestamp instead of manufacturing new activity from clock jitter.
    last_running_ms_ = qMax(last_running_ms_, PresentationClock::nowMs() - age);
}

double VehicleState::rpm() const { return rpm_; }
bool VehicleState::rpmAvailable() const { return rpm_available_; }
double VehicleState::speedKmh() const { return speed_kmh_; }
bool VehicleState::speedAvailable() const { return speed_available_; }
int VehicleState::rpmRemainingMs() const { return qMax(0,rpm_expiry_timer_->remainingTime()); }
int VehicleState::speedRemainingMs() const { return qMax(0,speed_expiry_timer_->remainingTime()); }
int VehicleState::temperatureRemainingMs() const { return qMax(0,temperature_expiry_timer_->remainingTime()); }
int VehicleState::fuelRemainingMs() const { return qMax(0,fuel_expiry_timer_->remainingTime()); }
int VehicleState::indicatorRemainingMs(const QString& name) const {
    return static_cast<int>(qMax<qint64>(0,indicator_expiry_.value(name)-indicator_clock_.elapsed()));
}
double VehicleState::temperatureCelsius() const { return temperature_celsius_; }
bool VehicleState::temperatureAvailable() const { return temperature_available_; }
double VehicleState::fuelPercent() const { return fuel_percent_; }
int VehicleState::fuelSourceBus() const { return fuel_source_bus_; }
bool VehicleState::fuelAvailable() const { return fuel_available_; }
bool VehicleState::canConnected() const { return can_connected_; }
bool VehicleState::multimediaConnected() const { return multimedia_connected_; }
bool VehicleState::can0Active() const { return can0_active_; }
bool VehicleState::can1Active() const { return can1_active_; }
int VehicleState::latestCanBus() const { return latest_can_bus_; }
QVariantMap VehicleState::indicators() const { return indicators_; }
QString VehicleState::mediaTitle() const { return media_title_; }
QString VehicleState::mediaArtist() const { return media_artist_; }
QString VehicleState::mediaAlbum() const { return media_album_; }
QString VehicleState::playbackState() const { return playback_state_; }
qint64 VehicleState::mediaDurationMs() const { return media_duration_ms_; }
qint64 VehicleState::mediaPositionMs() const { return media_position_ms_; }
int VehicleState::mediaVolume() const { return media_volume_; }
bool VehicleState::mediaMuted() const { return media_muted_; }
QString VehicleState::mediaArtwork() const { return media_artwork_; }

void VehicleState::setRpm(double value, bool available, int valid_for_ms)
{
    available = available && valid_for_ms > 0;
    if (available) rpm_expiry_timer_->start(valid_for_ms); else rpm_expiry_timer_->stop();
    if (available && assignIfDifferent(rpm_, value))
        emit rpmChanged();
    if (assignIfDifferent(rpm_available_, available))
        emit rpmAvailableChanged();
}

void VehicleState::setSpeedKmh(double value, bool available, int valid_for_ms)
{
    available = available && valid_for_ms > 0;
    if (available) speed_expiry_timer_->start(valid_for_ms);
    else speed_expiry_timer_->stop();
    if (available && assignIfDifferent(speed_kmh_, value))
        emit speedKmhChanged();
    if (assignIfDifferent(speed_available_, available))
        emit speedAvailableChanged();
}

void VehicleState::invalidateSpeed(quint8 bus_mask)
{
    if (bus_mask & 0x01) setSpeedKmh(speed_kmh_, false, 0);
}

void VehicleState::setTemperatureCelsius(double value, bool available, int valid_for_ms)
{
    available = available && valid_for_ms > 0;
    if (available) temperature_expiry_timer_->start(valid_for_ms); else temperature_expiry_timer_->stop();
    if (available && assignIfDifferent(temperature_celsius_, value))
        emit temperatureCelsiusChanged();
    if (assignIfDifferent(temperature_available_, available))
        emit temperatureAvailableChanged();
}

void VehicleState::invalidateSources(quint8 bus_mask)
{
    invalidateSpeed(bus_mask);
    invalidateIndicators(bus_mask);
    invalidateFuel(bus_mask);
    if (bus_mask & 0x01) {
        setRpm(rpm_,false,0);
        setTemperatureCelsius(temperature_celsius_,false,0);
    }
}

void VehicleState::applyFuelSample(int bus, const FuelTelemetry::Sample& sample)
{
    const int index=FuelTelemetry::indexForBus(bus);
    if (index<0 || sample.generation!=fuel_generations_[index]
        || sample.received_at<=fuel_sources_[index].received_at) return;
    fuel_sources_[index]=sample;
    fuel_sources_[index].available=sample.available && std::isfinite(sample.percent)
        && sample.percent>=0 && sample.percent<=100;
    selectFuel();
}

void VehicleState::invalidateFuel(quint8 bus_mask)
{
    for(const int bus : {0,2}) if(bus_mask & (1U<<bus)) {
        const int index=FuelTelemetry::indexForBus(bus);
        ++fuel_generations_[index];
        fuel_sources_[index]={};
    }
    selectFuel();
}

void VehicleState::selectFuel()
{
    const auto now=std::chrono::steady_clock::now();
    for(int index=0;index<2;++index) {
        const auto& sample=fuel_sources_[index];
        const auto age=std::chrono::duration_cast<std::chrono::milliseconds>(now-sample.received_at).count();
        if(sample.available && age>=0 && age<FuelTelemetry::TTL_MS[index]) {
            fuel_source_bus_=index==0 ? 0 : 2;
            publishFuelPercent(sample.percent,true,FuelTelemetry::TTL_MS[index]-static_cast<int>(age));
            return;
        }
    }
    fuel_source_bus_=-1;
    publishFuelPercent(fuel_percent_,false,0);
}

void VehicleState::publishFuelPercent(double value, bool available, int valid_for_ms)
{
    available = available && valid_for_ms > 0;
    if (available) fuel_expiry_timer_->start(valid_for_ms); else fuel_expiry_timer_->stop();
    if (available && assignIfDifferent(fuel_percent_, value))
        emit fuelPercentChanged();
    if (assignIfDifferent(fuel_available_, available))
        emit fuelAvailableChanged();
}

void VehicleState::setCanConnected(bool value)
{
    if (assignIfDifferent(can_connected_, value))
        emit canConnectedChanged();
}

void VehicleState::setMultimediaConnected(bool value)
{
    if (assignIfDifferent(multimedia_connected_, value))
        emit multimediaConnectedChanged();
}

void VehicleState::setCanBusSeen(int bus)
{
    if (bus == 0 && assignIfDifferent(can0_active_, true))
        emit can0ActiveChanged();
    if (bus == 1 && assignIfDifferent(can1_active_, true))
        emit can1ActiveChanged();
    if (assignIfDifferent(latest_can_bus_, bus))
        emit latestCanBusChanged();
}

void VehicleState::setIndicator(const QString& name, bool value, int valid_for_ms)
{
    if (valid_for_ms <= 0)
    {
        indicator_expiry_.remove(name);
        if (indicators_.remove(name) != 0) emit indicatorsChanged();
        if (indicator_expiry_.isEmpty()) indicator_expiry_timer_->stop();
        return;
    }
    indicator_expiry_.insert(name, indicator_clock_.elapsed() + valid_for_ms);
    if (!indicator_expiry_timer_->isActive()) indicator_expiry_timer_->start();
    if (indicators_.value(name).toBool() == value &&
        indicators_.contains(name))
        return;
    indicators_.insert(name, value);
    emit indicatorsChanged();
}

void VehicleState::invalidateIndicators(quint8 bus_mask)
{
    if (bus_mask & 0x01) {
        const auto next = turn_request_.generation + 1;
        turn_request_ = {};
        turn_request_.generation = next;
    }
    if (bus_mask != 0xFF)
    {
        if (bus_mask & 0x01)
            for (const char* name : {"left_turn_signal", "right_turn_signal", "high_beam_enabled"})
                setIndicator(QString::fromLatin1(name), false, 0);
        if (bus_mask & 0x04)
            for (const char* name : {"position_lights_enabled", "low_beam_enabled", "driver_door_open", "hazard_enabled"})
                setIndicator(QString::fromLatin1(name), false, 0);
        if (bus_mask & 0x02) setIndicator(QStringLiteral("reverse_enabled"),false,0);
        return;
    }
    indicator_expiry_timer_->stop();
    indicator_expiry_.clear();
    if (indicators_.isEmpty()) return;
    indicators_.clear();
    emit indicatorsChanged();
}

void VehicleState::expireIndicators()
{
    const qint64 now = indicator_clock_.elapsed();
    bool changed = false;
    for (auto it = indicator_expiry_.begin(); it != indicator_expiry_.end();)
    {
        if (it.value() > now) { ++it; continue; }
        indicators_.remove(it.key());
        it = indicator_expiry_.erase(it);
        changed = true;
    }
    if (indicator_expiry_.isEmpty()) indicator_expiry_timer_->stop();
    if (changed) emit indicatorsChanged();
}

void VehicleState::setMediaTitle(const QString& value)
{
    if (assignIfDifferent(media_title_, value))
        emit mediaTitleChanged();
}

void VehicleState::setMediaArtist(const QString& value)
{
    if (assignIfDifferent(media_artist_, value))
        emit mediaArtistChanged();
}

void VehicleState::setMediaAlbum(const QString& value)
{
    if (assignIfDifferent(media_album_, value))
        emit mediaAlbumChanged();
}

void VehicleState::setPlaybackState(const QString& value)
{
    if (assignIfDifferent(playback_state_, value))
        emit playbackStateChanged();
}

void VehicleState::setMediaDurationMs(qint64 value)
{
    if (assignIfDifferent(media_duration_ms_, value))
        emit mediaDurationMsChanged();
}

void VehicleState::setMediaPositionMs(qint64 value)
{
    if (assignIfDifferent(media_position_ms_, value))
        emit mediaPositionMsChanged();
}

void VehicleState::setMediaVolume(int value)
{
    if (assignIfDifferent(media_volume_, value))
        emit mediaVolumeChanged();
}

void VehicleState::setMediaMuted(bool value)
{
    if (assignIfDifferent(media_muted_, value))
        emit mediaMutedChanged();
}

void VehicleState::setMediaArtwork(const QString& value)
{
    if (assignIfDifferent(media_artwork_, value))
        emit mediaArtworkChanged();
}
