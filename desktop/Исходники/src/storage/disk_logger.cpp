#include "disk_logger.h"

#include "../GLOBAL.h"
#include "../protocol/packet_log.h"

#include <QByteArray>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <utility>
#include <vector>

namespace
{
constexpr int DRAIN_INTERVAL_MS = 50;
constexpr std::size_t MAX_BATCH = 256;
constexpr std::size_t MAX_STOP_DRAIN_FAILURES = 2;

bool transient_sqlite_error(const QSqlError& error)
{
    const QString native_code = error.nativeErrorCode().trimmed();
    if (native_code == QStringLiteral("5") ||
        native_code == QStringLiteral("6"))
        return true;

    const QString text = error.text();
    return text.contains(
               QStringLiteral("database is locked"),Qt::CaseInsensitive) ||
           text.contains(
               QStringLiteral("database is busy"),Qt::CaseInsensitive);
}

struct T_PREPARED_Telemetry
{
    qint64 computer_time_ms = 0;
    qint64 program_time_ms = 0;
    QString client;
    std::uint16_t packet_id = 0;
    QString value_text;
    QByteArray value_raw;
};
}

DISK_Logger::DISK_Logger(QObject* parent):
    QObject(parent),
    storage_ring(STORAGE_QUEUE_CAPACITY)
{
}

DISK_Logger::~DISK_Logger()
{
    // Normal shutdown calls stop() through the storage thread before the
    // thread is quit. Keep the destructor safe for that same-thread case.
    if (thread() == QThread::currentThread())stop();
}

bool DISK_Logger::enqueue(
    T_CLIENT client,
    const T_Packet& packet,
    qint64 program_time)
{
    const T_STORED_Telemetry stored{
        client,
        packet,
        QDateTime::currentMSecsSinceEpoch(),
        program_time};

    std::lock_guard<std::mutex> lock(ingress_mutex);
    if (!accepting)return false;

    const bool dropped = storage_ring.push_drop_oldest(stored);
    if (dropped)ingress_dropped.fetch_add(1,std::memory_order_relaxed);
    return !dropped;
}

bool DISK_Logger::ready() const
{
    return logger_ready && database.isOpen();
}

void DISK_Logger::start(
    const QString& database_path,
    const QString& requested_session_id)
{
    if (logger_ready)
    {
        emit storage_ready(true);
        return;
    }

    close_database();
    session_id = requested_session_id;
    connection_name = QStringLiteral("Corsa_CORE_%1").arg(
        QUuid::createUuid().toString(QUuid::WithoutBraces));

    const QFileInfo database_file(database_path);
    QDir().mkpath(database_file.absolutePath());

    database = QSqlDatabase::addDatabase(
        QStringLiteral("QSQLITE"),connection_name);
    database.setDatabaseName(database_path);

    if (!database.open())
    {
        emit storage_error(database.lastError().text());
        close_database();
        emit storage_ready(false);
        return;
    }

    if (!exec_sql(QStringLiteral("PRAGMA journal_mode=WAL")) ||
        !exec_sql(QStringLiteral("PRAGMA synchronous=NORMAL")) ||
        !exec_sql(QStringLiteral("PRAGMA busy_timeout=3000")) ||
        !exec_sql(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS sessions("
            "session_id TEXT PRIMARY KEY,"
            "started_pc_ms INTEGER NOT NULL)")) ||
        !exec_sql(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS telemetry_packets("
            "record_id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "session_id TEXT NOT NULL,"
            "computer_time_ms INTEGER NOT NULL,"
            "program_time_ms INTEGER NOT NULL,"
            "client TEXT NOT NULL,"
            "packet_id INTEGER NOT NULL,"
            "value_text TEXT NOT NULL,"
            "value_raw BLOB NOT NULL)")) ||
        !exec_sql(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS telemetry_packets_time_index "
            "ON telemetry_packets(computer_time_ms)")))
    {
        close_database();
        emit storage_ready(false);
        return;
    }

    bool session_created = false;
    QString session_error;
    {
        QSqlQuery session_query(database);
        session_query.prepare(QStringLiteral(
            "INSERT INTO sessions(session_id,started_pc_ms) VALUES(?,?)"));
        session_query.addBindValue(session_id);
        session_query.addBindValue(QDateTime::currentMSecsSinceEpoch());
        session_created = session_query.exec();
        if (!session_created)session_error = session_query.lastError().text();
    }

    if (!session_created)
    {
        emit storage_error(session_error);
        close_database();
        emit storage_ready(false);
        return;
    }

    if (drain_timer == nullptr)
    {
        drain_timer = new QTimer(this);
        drain_timer->setInterval(DRAIN_INTERVAL_MS);
        drain_timer->setTimerType(Qt::PreciseTimer);
        connect(drain_timer,&QTimer::timeout,this,&DISK_Logger::drain);
    }

    logger_ready = true;
    {
        std::lock_guard<std::mutex> lock(ingress_mutex);
        accepting = true;
    }
    drain_timer->start();
    qInfo() << "[DISK] telemetry storage ready:" << database_path;
    emit storage_ready(true);
}

void DISK_Logger::stop()
{
    {
        std::lock_guard<std::mutex> lock(ingress_mutex);
        accepting = false;
    }

    if (drain_timer != nullptr)drain_timer->stop();

    std::size_t stalled_drains = 0;
    while (logger_ready &&
           (storage_ring.size() != 0 || !retry_batch.empty()))
    {
        const std::size_t before = storage_ring.size() + retry_batch.size();
        drain();
        const std::size_t after = storage_ring.size() + retry_batch.size();
        if (after < before)
        {
            stalled_drains = 0;
            continue;
        }
        if (++stalled_drains < MAX_STOP_DRAIN_FAILURES)continue;

        quint64 dropped = static_cast<quint64>(retry_batch.size());
        retry_batch.clear();
        std::vector<T_STORED_Telemetry> discarded;
        while (storage_ring.pop_batch(MAX_BATCH,discarded) != 0)
            dropped += static_cast<quint64>(discarded.size());
        if (dropped != 0)emit storage_records_dropped(dropped);
        break;
    }

    report_ingress_drops();
    close_database();
}

void DISK_Logger::drain()
{
    report_ingress_drops();
    if (!logger_ready)return;

    std::vector<T_STORED_Telemetry> batch;
    const bool retrying = !retry_batch.empty();
    if (retrying)
        batch.swap(retry_batch);
    else if (storage_ring.pop_batch(MAX_BATCH,batch) == 0)
        return;

    if (write_batch(batch))return;

    if (retrying && !last_write_error_transient)
    {
        emit storage_records_dropped(static_cast<quint64>(batch.size()));
        return;
    }

    retry_batch = std::move(batch);
}

bool DISK_Logger::exec_sql(const QString& command)
{
    QSqlQuery query(database);
    if (query.exec(command))return true;

    emit storage_error(query.lastError().text());
    return false;
}

bool DISK_Logger::write_batch(
    const std::vector<T_STORED_Telemetry>& batch)
{
    last_write_error_transient = false;
    std::vector<T_PREPARED_Telemetry> prepared;
    prepared.reserve(batch.size());
    quint64 invalid_packets = 0;

    for (const T_STORED_Telemetry& stored : batch)
    {
        QString value_text;
        if (!PACKET_LOG::value_to_text(stored.packet,value_text))
        {
            ++invalid_packets;
            qWarning() << "[DISK] telemetry packet could not be decoded:"
                       << stored.packet.id;
            continue;
        }

        const QByteArray value_raw = stored.packet.value.empty()
            ? QByteArray("")
            : QByteArray(
                  reinterpret_cast<const char*>(stored.packet.value.data()),
                  static_cast<qsizetype>(stored.packet.value.size()));
        prepared.push_back({
            stored.computer_time_ms,
            stored.program_time_ms,
            CLIENTS::name(stored.client),
            stored.packet.id,
            std::move(value_text),
            value_raw});
    }

    if (invalid_packets != 0)emit storage_records_dropped(invalid_packets);
    if (prepared.empty())return true;

    emit storage_write_started(static_cast<quint64>(prepared.size()));
    if (!database.transaction())
    {
        const QSqlError error = database.lastError();
        last_write_error_transient = transient_sqlite_error(error);
        emit storage_error(error.text());
        return false;
    }

    QSqlQuery query(database);
    if (!query.prepare(QStringLiteral(
            "INSERT INTO telemetry_packets("
            "session_id,computer_time_ms,program_time_ms,client,"
            "packet_id,value_text,value_raw) VALUES(?,?,?,?,?,?,?)")))
    {
        database.rollback();
        const QSqlError error = query.lastError();
        last_write_error_transient = transient_sqlite_error(error);
        emit storage_error(error.text());
        return false;
    }

    for (const T_PREPARED_Telemetry& stored : prepared)
    {
        query.bindValue(0,session_id);
        query.bindValue(1,stored.computer_time_ms);
        query.bindValue(2,stored.program_time_ms);
        query.bindValue(3,stored.client);
        query.bindValue(4,stored.packet_id);
        query.bindValue(5,stored.value_text);
        query.bindValue(6,stored.value_raw);

        if (query.exec())continue;

        database.rollback();
        const QSqlError error = query.lastError();
        last_write_error_transient = transient_sqlite_error(error);
        emit storage_error(error.text());
        return false;
    }

    if (database.commit())return true;

    database.rollback();
    const QSqlError error = database.lastError();
    last_write_error_transient = transient_sqlite_error(error);
    emit storage_error(error.text());
    return false;
}

void DISK_Logger::close_database()
{
    logger_ready = false;
    const QString old_connection_name = connection_name;
    if (database.isValid())database.close();
    database = QSqlDatabase();
    connection_name.clear();
    session_id.clear();
    if (!old_connection_name.isEmpty())
        QSqlDatabase::removeDatabase(old_connection_name);
}

void DISK_Logger::report_ingress_drops()
{
    const quint64 dropped = ingress_dropped.exchange(0,std::memory_order_relaxed);
    if (dropped != 0)emit storage_records_dropped(dropped);
}
