#pragma once

#include "vehicle_state.h"
#include <QLocalSocket>
#include <QTimer>
#include <QJsonObject>
#include <atomic>
#include <memory>

// Presentation snapshots only. This channel cannot request CAN/audio actions.
class FrontendIpc final : public QObject
{
    Q_OBJECT
public:
    explicit FrontendIpc(VehicleState* state, QObject* parent = nullptr);
    ~FrontendIpc() override;
    bool start(const QString& name, qint64 parent_pid);
    void setReady(bool ready);
    static QJsonObject snapshot(const VehicleState& state);
private:
    void readControl();
    void publish();
    void fail();
    VehicleState* state_;
    QLocalSocket socket_;
    QTimer timer_;
    QByteArray control_;
    QString token_;
    QString session_;
    quint64 sequence_ = 0;
    qint64 parent_pid_ = 0;
    bool failing_ = false;
    bool ready_ = true;
    std::shared_ptr<std::atomic_bool> parent_watch_stop_;
};
