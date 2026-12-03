#include "vehicle_state_bridge.h"

#include <QString>

namespace
{
QString fromTelemetry(const T_Telemetry_Value<std::string>& value)
{
    return QString::fromUtf8(value.value.data(),
                             static_cast<qsizetype>(value.value.size()));
}

int remainingFreshness(std::chrono::steady_clock::time_point received, int ttl)
{
    const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - received).count();
    return age >= 0 && age < ttl ? ttl - static_cast<int>(age) : 0;
}
}

VehicleStateBridge::VehicleStateBridge(
    STATE_Store* state_store,
    VehicleState* vehicle_state,
    QObject* parent)
    : QObject(parent)
    , state_store_(state_store)
    , vehicle_state_(vehicle_state)
{
}

void VehicleStateBridge::syncFromCore()
{
    if (state_store_ == nullptr || vehicle_state_ == nullptr)
        return;

    const T_Current_State& current = state_store_->current();
    vehicle_state_->setCanConnected(current.CAN.connection.connected);
    vehicle_state_->setMultimediaConnected(
        current.Multimedia.connection.connected);

    const T_Multimedia_State& multimedia = current.Multimedia;
    if (multimedia.track_title.valid)
        vehicle_state_->setMediaTitle(fromTelemetry(multimedia.track_title));
    if (multimedia.track_artist.valid)
        vehicle_state_->setMediaArtist(fromTelemetry(multimedia.track_artist));
    if (multimedia.track_album.valid)
        vehicle_state_->setMediaAlbum(fromTelemetry(multimedia.track_album));
    if (multimedia.playback_state.valid)
        vehicle_state_->setPlaybackState(
            fromTelemetry(multimedia.playback_state));
    if (multimedia.track_duration_ms.valid)
    {
        bool valid_duration = false;
        const qint64 duration = fromTelemetry(multimedia.track_duration_ms)
                                    .toLongLong(&valid_duration, 10);
        if (valid_duration && duration >= 0)
            vehicle_state_->setMediaDurationMs(duration);
    }
    if (multimedia.track_position_ms.valid &&
        multimedia.track_position_ms.value >= 0)
        vehicle_state_->setMediaPositionMs(multimedia.track_position_ms.value);
    if (multimedia.volume_percent.valid)
        vehicle_state_->setMediaVolume(multimedia.volume_percent.value);
    else if (multimedia.volume.valid)
        vehicle_state_->setMediaVolume(multimedia.volume.value);
    if (multimedia.muted.valid)
        vehicle_state_->setMediaMuted(multimedia.muted.value != 0);
}

void VehicleStateBridge::applyCanUpdate(const V28CanUpdate& update)
{
    if (vehicle_state_ == nullptr)
        return;
    vehicle_state_->recordEngineActivity(update.last_running_received_at);
    for(auto it=update.fuel_samples.cbegin();it!=update.fuel_samples.cend();++it)
        vehicle_state_->applyFuelSample(it.key(),it.value());
    for(auto it=update.extra_indicators.cbegin();it!=update.extra_indicators.cend();++it)
        vehicle_state_->setIndicator(it.key(),it->value,
            it->available ? remainingFreshness(it->received_at,it->ttl_ms) : 0);

    if (update.rpm_updated)
        vehicle_state_->setRpm(update.rpm, update.rpm_available,
            remainingFreshness(update.rpm_received_at, CorsaV28Decoder::RPM_FRESHNESS_MS));
    if (update.speed_updated)
        vehicle_state_->setSpeedKmh(update.speed_kmh, update.speed_available,
            remainingFreshness(update.speed_received_at, CorsaV28Decoder::SPEED_FRESHNESS_MS));
    if (update.temperature_updated)
        vehicle_state_->setTemperatureCelsius(update.temperature_celsius, update.temperature_available,
            remainingFreshness(update.temperature_received_at, CorsaV28Decoder::TEMPERATURE_FRESHNESS_MS));
    if (update.can0_seen)
        vehicle_state_->setCanBusSeen(0);
    if (update.can1_seen)
        vehicle_state_->setCanBusSeen(1);
    if (update.latest_bus >= 0)
        vehicle_state_->setCanBusSeen(update.latest_bus);
    if (update.high_beam_updated)
    {
        // Coalescing and queued GUI delivery consume, rather than restart,
        // the 500ms freshness window measured at original USB receipt.
        const int remaining = remainingFreshness(update.high_beam_received_at,
                                                CorsaV28Decoder::HIGH_BEAM_FRESHNESS_MS);
        vehicle_state_->setIndicator(QStringLiteral("high_beam_enabled"),
                                    update.high_beam_enabled, remaining);
    }
    if (update.turn_signals_updated)
    {
        vehicle_state_->applyTurnRequest(update.turn_request);
        const int remaining = update.turn_signals_available
            ? remainingFreshness(update.high_beam_received_at,
                                 CorsaV28Decoder::HIGH_BEAM_FRESHNESS_MS) : 0;
        vehicle_state_->setIndicator(QStringLiteral("left_turn_signal"), update.left_turn_active, remaining);
        vehicle_state_->setIndicator(QStringLiteral("right_turn_signal"), update.right_turn_active, remaining);
    }
    if (update.lighting_mode_updated)
    {
        const int remaining = update.lighting_mode_available
            ? remainingFreshness(update.lighting_mode_received_at,
                                 CorsaV28Decoder::LIGHTING_MODE_FRESHNESS_MS) : 0;
        vehicle_state_->setIndicator(QStringLiteral("position_lights_enabled"),
                                    update.position_lights_enabled, remaining);
        vehicle_state_->setIndicator(QStringLiteral("low_beam_enabled"),
                                    update.low_beam_enabled, remaining);
    }
}

void VehicleStateBridge::scheduleCanDelivery()
{
    // Called under can_mutex_; Qt always queues this callback onto GUI.
    if(can_delivery_posted_)return;
    can_delivery_posted_=true;
    QMetaObject::invokeMethod(this,[this]{drainCanUpdates();},Qt::QueuedConnection);
}

void VehicleStateBridge::enqueueIpcStatus(const IpcRead::Snapshot& value){
    QMutexLocker lock(&can_mutex_);
    if(value.generation<pending_ipc_.generation||(value.generation==pending_ipc_.generation&&value.revision<pending_ipc_.revision))return;
    pending_ipc_=value;
    if(ipc_delivery_posted_)return;
    ipc_delivery_posted_=true;
    QMetaObject::invokeMethod(this,[this]{
        IpcRead::Snapshot snapshot;
        {QMutexLocker guard(&can_mutex_);snapshot=pending_ipc_;ipc_delivery_posted_=false;}
        if(vehicle_state_)vehicle_state_->setIpcStatus(snapshot);
    },Qt::QueuedConnection);
}

void VehicleStateBridge::enqueueCanUpdate(const V28CanUpdate& u)
{
    QMutexLocker lock(&can_mutex_);
    auto& p=pending_can_;
    if (u.last_running_received_at > p.last_running_received_at) {
        p.last_running_received_at=u.last_running_received_at;
    }
    for(auto it=u.fuel_samples.cbegin();it!=u.fuel_samples.cend();++it)p.fuel_samples.insert(it.key(),it.value());
    for(auto it=u.extra_indicators.cbegin();it!=u.extra_indicators.cend();++it)p.extra_indicators.insert(it.key(),it.value());
    if(u.rpm_updated){p.rpm_updated=true;p.rpm=u.rpm;p.rpm_available=u.rpm_available;p.rpm_received_at=u.rpm_received_at;}
    if(u.speed_updated){p.speed_updated=true;p.speed_kmh=u.speed_kmh;p.speed_available=u.speed_available;p.speed_received_at=u.speed_received_at;}
    if(u.temperature_updated){p.temperature_updated=true;p.temperature_celsius=u.temperature_celsius;p.temperature_available=u.temperature_available;p.temperature_received_at=u.temperature_received_at;}
    if(u.high_beam_updated){p.high_beam_updated=true;p.high_beam_enabled=u.high_beam_enabled;p.high_beam_received_at=u.high_beam_received_at;}
    if(u.turn_signals_updated){
        p.turn_signals_updated=true;p.turn_signals_available=u.turn_signals_available;
        p.left_turn_active=u.left_turn_active;p.right_turn_active=u.right_turn_active;p.high_beam_received_at=u.high_beam_received_at;
        if(p.turn_request.generation!=u.turn_request.generation)p.turn_request.events.clear();
        p.turn_request.generation=u.turn_request.generation;p.turn_request.mode=u.turn_request.mode;
        p.turn_request.received_at=u.turn_request.received_at;
        TurnRequest::append(p.turn_request.events,u.turn_request.events);
    }
    if(u.lighting_mode_updated){p.lighting_mode_updated=true;p.lighting_mode_available=u.lighting_mode_available;p.position_lights_enabled=u.position_lights_enabled;p.low_beam_enabled=u.low_beam_enabled;p.lighting_mode_received_at=u.lighting_mode_received_at;}
    p.can0_seen|=u.can0_seen;p.can1_seen|=u.can1_seen;
    if(u.latest_bus>=0)p.latest_bus=u.latest_bus;
    scheduleCanDelivery();
}

void VehicleStateBridge::enqueueSourceInvalidation(quint8 mask)
{
    QMutexLocker lock(&can_mutex_);
    for(int bus=0;bus<3;++bus)if(mask&(1U<<bus)) {
        ++pending_resets_[bus];pending_can_.fuel_samples.remove(bus);
    }
    for(auto it=pending_can_.extra_indicators.begin();it!=pending_can_.extra_indicators.end();)
        if(mask&(1U<<it->bus))it=pending_can_.extra_indicators.erase(it);else ++it;
    if(mask&1){pending_can_.rpm_updated=false;pending_can_.speed_updated=false;pending_can_.temperature_updated=false;
        pending_can_.high_beam_updated=false;pending_can_.turn_signals_updated=false;pending_can_.turn_request={};
        pending_can_.can0_seen=false;}
    if(mask&2)pending_can_.can1_seen=false;
    if(mask&4)pending_can_.lighting_mode_updated=false;
    scheduleCanDelivery();
}

void VehicleStateBridge::drainCanUpdates()
{
    V28CanUpdate update;std::array<quint64,3> resets;
    {
        QMutexLocker lock(&can_mutex_);update=std::move(pending_can_);pending_can_={};
        resets=pending_resets_;pending_resets_={};can_delivery_posted_=false;
    }
    if(!vehicle_state_)return;
    // Counts preserve repeated session generations while data remains coalesced.
    for(int bus=0;bus<3;++bus)for(quint64 i=0;i<resets[bus];++i)vehicle_state_->invalidateSources(1U<<bus);
    applyCanUpdate(update);
}
