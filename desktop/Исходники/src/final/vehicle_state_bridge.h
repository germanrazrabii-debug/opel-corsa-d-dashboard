#pragma once

#include "corsa_v28_decoder.h"
#include "vehicle_state.h"
#include "../state/state_store.h"

#include <QObject>
#include <QMutex>

// Receives coalesced background-thread CAN updates and state-store changes in
// the main thread. The frontend receives only VehicleState snapshots.
class VehicleStateBridge final : public QObject
{
    Q_OBJECT

public:
    VehicleStateBridge(
        STATE_Store* state_store,
        VehicleState* vehicle_state,
        QObject* parent = nullptr);

public slots:
    void syncFromCore();
    void applyCanUpdate(const V28CanUpdate& update);
    // Thread-safe producer entrypoints; one outstanding GUI notification.
    void enqueueCanUpdate(const V28CanUpdate& update);
    void enqueueSourceInvalidation(quint8 mask);
    void enqueueIpcStatus(const IpcRead::Snapshot& snapshot);

private:
    void scheduleCanDelivery();
    void drainCanUpdates();
    QMutex can_mutex_;
    V28CanUpdate pending_can_;
    std::array<quint64,3> pending_resets_{};
    bool can_delivery_posted_=false;
    IpcRead::Snapshot pending_ipc_;
    bool ipc_delivery_posted_=false;
    STATE_Store* state_store_ = nullptr;
    VehicleState* vehicle_state_ = nullptr;
};
