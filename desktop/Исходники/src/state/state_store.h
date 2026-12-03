#pragma once

#include "current_state.h"
#include "device_registry.h"
#include "../protocol/packet.h"

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include <deque>

class STATE_Store: public QObject
{
    Q_OBJECT

public:
    explicit STATE_Store(QObject* parent = nullptr);

    bool update(T_CLIENT client,const T_Packet& packet);
    void set_connected(T_CLIENT client,bool connected);
    void make_snapshot();

    qint64 now_ms() const;
    const T_Current_State& current() const;
    const std::deque<T_State_Snapshot>& history() const;

signals:
    void state_updated();
    void history_updated();

private:
    T_ESP_State* esp_state(T_CLIENT client);
    T_CONNECTION* connection(T_CLIENT client);
    bool has_any_data() const;

    QElapsedTimer program_timer;
    QTimer snapshot_timer;
    T_Current_State current_state;
    std::deque<T_State_Snapshot> state_history;
    bool data_received = false;
};
