#pragma once

#include "../protocol/packet.h"
#include "../state/device_registry.h"
#include "../util/bounded_ring.h"

#include <QObject>
#include <QSqlDatabase>
#include <QString>

#include <atomic>
#include <cstddef>
#include <mutex>
#include <vector>

class QTimer;

class DISK_Logger: public QObject
{
    Q_OBJECT

public:
    explicit DISK_Logger(QObject* parent = nullptr);
    ~DISK_Logger() override;

    // Thread-safe ingress used by the GUI thread. It only copies the packet
    // into a bounded queue; all SQLite work remains in the storage thread.
    bool enqueue(T_CLIENT client,const T_Packet& packet,qint64 program_time);
    bool ready() const;

signals:
    void storage_error(const QString& error);
    void storage_ready(bool ready);
    void storage_write_started(quint64 records);
    void storage_records_dropped(quint64 count);

public slots:
    // Must be called after moveToThread(), from the storage thread.
    void start(const QString& database_path,const QString& session_id);
    void stop();

private slots:
    void drain();

private:
    struct T_STORED_Telemetry
    {
        T_CLIENT client = T_CLIENT::unknown;
        T_Packet packet;
        qint64 computer_time_ms = 0;
        qint64 program_time_ms = 0;
    };

    bool exec_sql(const QString& command);
    bool write_batch(const std::vector<T_STORED_Telemetry>& batch);
    void close_database();
    void report_ingress_drops();

    static constexpr std::size_t STORAGE_QUEUE_CAPACITY = 8192;
    BOUNDED_Ring<T_STORED_Telemetry> storage_ring;
    QTimer* drain_timer = nullptr;
    QString connection_name;
    QString session_id;
    QSqlDatabase database;
    std::vector<T_STORED_Telemetry> retry_batch;
    std::atomic<quint64> ingress_dropped{0};
    mutable std::mutex ingress_mutex;
    bool accepting = false;
    bool logger_ready = false;
    bool last_write_error_transient = false;
};
