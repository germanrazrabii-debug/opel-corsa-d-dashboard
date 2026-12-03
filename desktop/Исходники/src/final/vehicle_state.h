#pragma once

#include <QObject>
#include <QString>
#include <QVariantMap>
#include <QElapsedTimer>
#include <QHash>
#include <QTimer>
#include "fuel_sample.h"
#include "turn_request.h"
#include "../diagnostics/ipc_status_reader.h"

// The presentation state serialized to the local frontend. It contains values, not
// packets, DBC bit positions, or SQLite objects.
class VehicleState final : public QObject
{
    Q_OBJECT

    Q_PROPERTY(double rpm READ rpm NOTIFY rpmChanged)
    Q_PROPERTY(bool rpmAvailable READ rpmAvailable NOTIFY rpmAvailableChanged)
    Q_PROPERTY(double speedKmh READ speedKmh NOTIFY speedKmhChanged)
    Q_PROPERTY(bool speedAvailable READ speedAvailable NOTIFY speedAvailableChanged)
    Q_PROPERTY(double temperatureCelsius READ temperatureCelsius
               NOTIFY temperatureCelsiusChanged)
    Q_PROPERTY(bool temperatureAvailable READ temperatureAvailable
               NOTIFY temperatureAvailableChanged)
    Q_PROPERTY(double fuelPercent READ fuelPercent NOTIFY fuelPercentChanged)
    Q_PROPERTY(bool fuelAvailable READ fuelAvailable NOTIFY fuelAvailableChanged)
    Q_PROPERTY(bool canConnected READ canConnected NOTIFY canConnectedChanged)
    Q_PROPERTY(bool multimediaConnected READ multimediaConnected
               NOTIFY multimediaConnectedChanged)
    Q_PROPERTY(bool can0Active READ can0Active NOTIFY can0ActiveChanged)
    Q_PROPERTY(bool can1Active READ can1Active NOTIFY can1ActiveChanged)
    Q_PROPERTY(int latestCanBus READ latestCanBus NOTIFY latestCanBusChanged)
    Q_PROPERTY(QVariantMap indicators READ indicators NOTIFY indicatorsChanged)
    Q_PROPERTY(QString mediaTitle READ mediaTitle NOTIFY mediaTitleChanged)
    Q_PROPERTY(QString mediaArtist READ mediaArtist NOTIFY mediaArtistChanged)
    Q_PROPERTY(QString mediaAlbum READ mediaAlbum NOTIFY mediaAlbumChanged)
    Q_PROPERTY(QString playbackState READ playbackState NOTIFY playbackStateChanged)
    Q_PROPERTY(qint64 mediaDurationMs READ mediaDurationMs
               NOTIFY mediaDurationMsChanged)
    Q_PROPERTY(qint64 mediaPositionMs READ mediaPositionMs
               NOTIFY mediaPositionMsChanged)
    Q_PROPERTY(int mediaVolume READ mediaVolume NOTIFY mediaVolumeChanged)
    Q_PROPERTY(bool mediaMuted READ mediaMuted NOTIFY mediaMutedChanged)
    Q_PROPERTY(QString mediaArtwork READ mediaArtwork NOTIFY mediaArtworkChanged)

public:
    explicit VehicleState(QObject* parent = nullptr);
    const IpcRead::Snapshot& ipcStatus()const{return ipc_status_;}
    void setIpcStatus(const IpcRead::Snapshot& value);
    const TurnRequest::Sample& turnRequest() const { return turn_request_; }
    void applyTurnRequest(const TurnRequest::Sample& sample);
    void recordEngineActivity(std::chrono::steady_clock::time_point received);
    double lastRunningMs() const { return last_running_ms_; }

    double rpm() const;
    bool rpmAvailable() const;
    double speedKmh() const;
    bool speedAvailable() const;
    int rpmRemainingMs() const;
    int speedRemainingMs() const;
    int temperatureRemainingMs() const;
    int fuelRemainingMs() const;
    int indicatorRemainingMs(const QString& name) const;
    double temperatureCelsius() const;
    bool temperatureAvailable() const;
    double fuelPercent() const;
    int fuelSourceBus() const;
    bool fuelAvailable() const;
    bool canConnected() const;
    bool multimediaConnected() const;
    bool can0Active() const;
    bool can1Active() const;
    int latestCanBus() const;
    QVariantMap indicators() const;
    QString mediaTitle() const;
    QString mediaArtist() const;
    QString mediaAlbum() const;
    QString playbackState() const;
    qint64 mediaDurationMs() const;
    qint64 mediaPositionMs() const;
    int mediaVolume() const;
    int mediaOutputVolume() const { return media_output_volume_; }
    bool mediaMuted() const;
    QString mediaArtwork() const;

    void setRpm(double value, bool available, int valid_for_ms = 1000);
    void setSpeedKmh(double value, bool available, int valid_for_ms = 1000);
    void invalidateSpeed(quint8 bus_mask = 0xFF);
    void setTemperatureCelsius(double value, bool available, int valid_for_ms = 2000);
    void invalidateSources(quint8 bus_mask = 0xFF);
    void applyFuelSample(int bus, const FuelTelemetry::Sample& sample);
    void setCanConnected(bool value);
    void setMultimediaConnected(bool value);
    void setCanBusSeen(int bus);
    // Missing map entry means unknown; false means a fresh, confirmed OFF.
    // Call only for a newly decoded, verified source sample, never for a
    // repeated aggregate snapshot. Freshness is chosen by that source.
    void setIndicator(const QString& name, bool value, int valid_for_ms);
    void invalidateIndicators(quint8 bus_mask = 0xFF);
    void setMediaTitle(const QString& value);
    void setMediaArtist(const QString& value);
    void setMediaAlbum(const QString& value);
    void setPlaybackState(const QString& value);
    void setMediaDurationMs(qint64 value);
    void setMediaPositionMs(qint64 value);
    void setMediaVolume(int value);
    void setMediaOutputVolume(int value) { media_output_volume_ = value; }
    void setMediaMuted(bool value);
    void setMediaArtwork(const QString& value);

signals:
    void rpmChanged();
    void rpmAvailableChanged();
    void speedKmhChanged();
    void speedAvailableChanged();
    void temperatureCelsiusChanged();
    void temperatureAvailableChanged();
    void fuelPercentChanged();
    void fuelAvailableChanged();
    void canConnectedChanged();
    void multimediaConnectedChanged();
    void can0ActiveChanged();
    void can1ActiveChanged();
    void latestCanBusChanged();
    void indicatorsChanged();
    void mediaTitleChanged();
    void mediaArtistChanged();
    void mediaAlbumChanged();
    void playbackStateChanged();
    void mediaDurationMsChanged();
    void mediaPositionMsChanged();
    void mediaVolumeChanged();
    void mediaMutedChanged();
    void mediaArtworkChanged();

private:
    IpcRead::Snapshot ipc_status_;
    TurnRequest::Sample turn_request_;
    std::chrono::steady_clock::time_point last_running_received_at_{};
    double last_running_ms_ = -1.;
    void selectFuel();
    void invalidateFuel(quint8 bus_mask);
    void publishFuelPercent(double value, bool available, int valid_for_ms);
    void expireIndicators();
    template<typename T>
    static bool assignIfDifferent(T& target, const T& value)
    {
        if (target == value)
            return false;
        target = value;
        return true;
    }

    double rpm_ = 0.0;
    bool rpm_available_ = false;
    double speed_kmh_ = 0.0;
    bool speed_available_ = false;
    QTimer* speed_expiry_timer_ = nullptr;
    QTimer* rpm_expiry_timer_ = nullptr;
    QTimer* temperature_expiry_timer_ = nullptr;
    QTimer* fuel_expiry_timer_ = nullptr;
    double temperature_celsius_ = 0.0;
    bool temperature_available_ = false;
    double fuel_percent_ = 0;
    int fuel_source_bus_ = -1;
    std::array<FuelTelemetry::Sample,2> fuel_sources_{};
    std::array<quint64,2> fuel_generations_{};
    bool fuel_available_ = false;
    bool can_connected_ = false;
    bool multimedia_connected_ = false;
    bool can0_active_ = false;
    bool can1_active_ = false;
    int latest_can_bus_ = -1;
    QVariantMap indicators_;
    QElapsedTimer indicator_clock_;
    QHash<QString, qint64> indicator_expiry_;
    QTimer* indicator_expiry_timer_ = nullptr;
    QString media_title_;
    QString media_artist_;
    QString media_album_;
    QString playback_state_;
    qint64 media_duration_ms_ = 0;
    qint64 media_position_ms_ = 0;
    int media_volume_ = -1;
    int media_output_volume_ = -1;
    bool media_muted_ = false;
    QString media_artwork_;
};
