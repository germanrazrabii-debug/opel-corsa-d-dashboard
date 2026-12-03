#include "can_frame_logger.h"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

#include <cstddef>
#include <utility>
#include <vector>

namespace
{
constexpr int SCHEMA_VERSION = 6;
constexpr std::size_t MAX_BATCH = 512;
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

bool sqlite_constraint_error(const QSqlError& error)
{
    bool valid = false;
    const int code = error.nativeErrorCode().trimmed().toInt(&valid);
    // SQLite's extended constraint codes retain SQLITE_CONSTRAINT (19)
    // in the low byte. Do not quarantine BUSY, I/O or disk-full failures.
    return valid && (code & 0xFF) == 19;
}
}

CAN_Frame_Logger::CAN_Frame_Logger(
    BOUNDED_Ring<T_STORED_CAN_Frame>* storage_ring,
    QObject* parent):QObject(parent),ring(storage_ring)
{
    drain_timer = new QTimer(this);
    drain_timer->setInterval(50);
    drain_timer->setTimerType(Qt::PreciseTimer);
    connect(drain_timer,&QTimer::timeout,this,&CAN_Frame_Logger::drain);
}

CAN_Frame_Logger::~CAN_Frame_Logger()
{
    stop();
}

bool CAN_Frame_Logger::ready() const
{
    return logger_ready && storage_healthy && database.isOpen();
}

void CAN_Frame_Logger::start(
    const QString& database_path,
    const QString& session_id)
{
    if (logger_ready)return;

    persisted_sequences.fill(T_PERSISTED_Sequence{});
    current_session_id = session_id;
    connection_name = QStringLiteral("Corsa_CAN_%1").arg(
        QUuid::createUuid().toString(QUuid::WithoutBraces));

    const QFileInfo database_file(database_path);
    QDir().mkpath(database_file.absolutePath());
    database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),connection_name);
    database.setDatabaseName(database_path);

    if (!database.open())
    {
        emit storage_error(database.lastError().text());
        emit storage_ready(false);
        return;
    }

    if (!execute(QStringLiteral("PRAGMA journal_mode=WAL")) ||
        !execute(QStringLiteral("PRAGMA synchronous=NORMAL")) ||
        !execute(QStringLiteral("PRAGMA busy_timeout=3000")) ||
        !execute(QStringLiteral("PRAGMA foreign_keys=ON")) ||
        !migrate_schema())
    {
        emit storage_ready(false);
        return;
    }

    logger_ready = true;
    storage_healthy = true;
    // Metadata stays owned by the bounded retry queue until its transaction
    // (including dependent RAW/lifecycle rows) has actually committed.
    if (!pending_epochs.empty() || !pending_lifecycles.empty())drain();
    drain_timer->start();
    emit storage_ready(storage_healthy);
}

void CAN_Frame_Logger::stop()
{
    if (drain_timer != nullptr)drain_timer->stop();
    // TCP уже остановлен, поэтому очередь больше не растёт. На штатном выходе
    // дописываем весь хвост. Постоянная блокировка БД не должна навсегда
    // подвешивать завершение приложения: после двух безрезультатных drain
    // оставшийся хвост явно учитывается как потерянный.
    std::size_t stalled_drains = 0;
    while (logger_ready && (ring->size() != 0 || !retry_batch.empty()
           || !pending_epochs.empty() || !pending_lifecycles.empty()))
    {
        const std::size_t before = ring->size() + retry_batch.size()
            + pending_epochs.size() + pending_lifecycles.size();
        drain();
        const std::size_t after = ring->size() + retry_batch.size()
            + pending_epochs.size() + pending_lifecycles.size();
        if (after < before)
        {
            stalled_drains = 0;
            continue;
        }
        if (++stalled_drains < MAX_STOP_DRAIN_FAILURES)continue;

        quint64 dropped = static_cast<quint64>(retry_batch.size());
        retry_batch.clear();
        std::vector<T_STORED_CAN_Frame> discarded;
        while (ring->pop_batch(MAX_BATCH,discarded) != 0)
            dropped += static_cast<quint64>(discarded.size());
        if (dropped != 0)emit storage_frames_dropped(dropped);
        break;
    }
    if (!pending_epochs.empty() || !pending_lifecycles.empty())
        emit storage_error(QStringLiteral("CAN metadata shutdown dropped %1 epochs and %2 lifecycle events after bounded failures")
            .arg(pending_epochs.size()).arg(pending_lifecycles.size()));
    pending_epochs.clear();
    pending_lifecycles.clear();
    std::size_t audit_failures=0;
    for(;;){
        bool empty;{QMutexLocker lock(&tx_mutex_);empty=tx_events_.isEmpty();}
        if(empty||!logger_ready)break;
        if(drain_tx_events())audit_failures=0;
        else if(++audit_failures>=MAX_STOP_DRAIN_FAILURES)break;
    }
    quint64 audit_lost=0;
    {QMutexLocker lock(&tx_mutex_);audit_lost=tx_events_.size();tx_events_.clear();tx_notification_=false;}
    if(audit_lost){qWarning()<<"TX audit shutdown drops"<<audit_lost;
        emit storage_error(QStringLiteral("TX audit shutdown dropped %1 events after bounded failures").arg(audit_lost));}
    logger_ready = false;
    storage_healthy = false;

    if (!connection_name.isEmpty())
    {
        const QString old_connection_name = connection_name;
        database.close();
        database = QSqlDatabase();
        QSqlDatabase::removeDatabase(old_connection_name);
        connection_name.clear();
    }
}

void CAN_Frame_Logger::register_epoch(const T_CAN_STREAM_Epoch& epoch)
{
    // No SQLite work here: the timer commits metadata before dependent RAW.
    // A duplicate delivery must not consume another bounded queue entry.
    for (auto& pending : pending_epochs)
        if (pending.epoch_id == epoch.epoch_id){pending=epoch;return;}
    if (pending_epochs.size() >= MAX_PENDING_METADATA)
    {
        emit storage_error(QStringLiteral("CAN epoch metadata queue full; dropped epoch %1 (limit %2)")
            .arg(epoch.epoch_id).arg(MAX_PENDING_METADATA));
        return;
    }
    pending_epochs.push_back(epoch);
}

void CAN_Frame_Logger::register_tx_request(
    const T_CAN_TX_Request& request,
    qint64 computer_time_ms)
{
    if (!logger_ready)return;
    const QByteArray data(
        reinterpret_cast<const char*>(request.data.data()),
        static_cast<qsizetype>(request.data.size()));
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT INTO can_tx_events("
        "session_id,request_id,requested_pc_ms,bus,can_id,flags,dlc,data) "
        "VALUES(?,?,?,?,?,?,?,?)"));
    query.addBindValue(current_session_id);
    query.addBindValue(static_cast<qulonglong>(request.request_id));
    query.addBindValue(computer_time_ms);
    query.addBindValue(request.bus);
    query.addBindValue(static_cast<qulonglong>(request.can_id));
    query.addBindValue(request.flags);
    query.addBindValue(request.dlc);
    query.addBindValue(data);
    if (!query.exec())emit storage_error(query.lastError().text());
}

bool CAN_Frame_Logger::ensure_implicit_epoch(qint64 computer_time_ms)
{
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT OR IGNORE INTO can_stream_epochs("
        "session_id,epoch_id,reason,started_pc_ms,first_bus,"
        "first_timestamp_us,first_sequence) VALUES(?,?,?,?,?,?,?)"));
    query.addBindValue(current_session_id);
    query.addBindValue(0);
    query.addBindValue(QStringLiteral("INITIAL"));
    query.addBindValue(computer_time_ms);
    query.addBindValue(0);
    query.addBindValue(0);
    query.addBindValue(0);
    if (query.exec())return true;
    last_write_error_transient = transient_sqlite_error(query.lastError());
    emit storage_error(query.lastError().text());
    return false;
}

void CAN_Frame_Logger::register_tx_result(
    const T_CAN_TX_Result& result,
    qint64 computer_time_ms)
{
    if (!logger_ready)return;
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "UPDATE can_tx_events SET completed_pc_ms=?,status=?,"
        "esp_timestamp_us=? WHERE session_id=? AND request_id=?"));
    query.addBindValue(computer_time_ms);
    query.addBindValue(static_cast<std::uint8_t>(result.status));
    query.addBindValue(static_cast<qulonglong>(result.timestamp_us));
    query.addBindValue(current_session_id);
    query.addBindValue(static_cast<qulonglong>(result.request_id));
    if (!query.exec())
    {
        emit storage_error(query.lastError().text());
        return;
    }
    if (query.numRowsAffected() != 1)
        emit storage_error(QStringLiteral("CAN_TX_RESULT без известного request_id"));
}

void CAN_Frame_Logger::register_bus_lifecycle(
    const T_CAN_BUS_Lifecycle& lifecycle,
    quint64 epoch_id,
    qint64 computer_time_ms)
{
    const auto event = static_cast<std::uint8_t>(lifecycle.event);
    if (lifecycle.bus >= CorsaCanProtocol::MAX_BUS_COUNT ||
        event < 1 || event > 6 || lifecycle.state_flags > 7)
    {
        emit storage_error(QStringLiteral("CAN lifecycle rejected: invalid metadata epoch=%1 bus=%2 event=%3 state=%4")
            .arg(epoch_id).arg(lifecycle.bus).arg(event).arg(lifecycle.state_flags));
        return;
    }
    if (pending_lifecycles.size() >= MAX_PENDING_METADATA)
    {
        emit storage_error(QStringLiteral("CAN lifecycle metadata queue full; dropped event (limit %1)")
            .arg(MAX_PENDING_METADATA));
        return;
    }
    pending_lifecycles.push_back({lifecycle,epoch_id,computer_time_ms});
}

bool CAN_Frame_Logger::write_lifecycle(
    const T_CAN_BUS_Lifecycle& lifecycle,quint64 epoch_id,qint64 computer_time_ms,
    bool& constraint_error)
{
    constraint_error = false;
    if (epoch_id == 0 && !ensure_implicit_epoch(computer_time_ms))
    {
        emit storage_error(QStringLiteral("Не удалось создать неявную CAN-эпоху"));
        return false;
    }
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT INTO can_bus_lifecycle("
        "session_id,epoch_id,computer_time_ms,esp_timestamp_us,bus,"
        "event,state_flags,sequence,reason) VALUES(?,?,?,?,?,?,?,?,?)"));
    query.addBindValue(current_session_id);
    query.addBindValue(static_cast<qulonglong>(epoch_id));
    query.addBindValue(computer_time_ms);
    query.addBindValue(static_cast<qulonglong>(lifecycle.timestamp_us));
    query.addBindValue(lifecycle.bus);
    query.addBindValue(static_cast<std::uint8_t>(lifecycle.event));
    query.addBindValue(lifecycle.state_flags);
    query.addBindValue(static_cast<qulonglong>(lifecycle.sequence));
    query.addBindValue(static_cast<qulonglong>(lifecycle.reason));
    if (query.exec())return true;
    constraint_error = sqlite_constraint_error(query.lastError());
    last_write_error_transient = transient_sqlite_error(query.lastError());
    emit storage_error(query.lastError().text());
    return false;
}

void CAN_Frame_Logger::drain()
{
    if (!logger_ready)return;

    std::vector<T_STORED_CAN_Frame> batch;
    const bool retrying = !retry_batch.empty();
    if (retrying)
        batch.swap(retry_batch);
    else if (ring->pop_batch(MAX_BATCH,batch) == 0
             && pending_epochs.empty() && pending_lifecycles.empty())
        return;

    if (write_batch(batch))
    {
        if (!storage_healthy){storage_healthy=true;emit storage_ready(true);}
        return;
    }
    if (storage_healthy){storage_healthy=false;emit storage_ready(false);}

    // SQLITE_BUSY/SQLITE_LOCKED is a normal transient conflict between the
    // telemetry and raw-CAN writers. Never discard a complete 512-frame batch
    // merely because two consecutive 3 s busy timeouts expired. The bounded
    // ring provides backpressure accounting while this exact batch is retried.
    if (retrying && !last_write_error_transient)
    {
        emit storage_frames_dropped(static_cast<quint64>(batch.size()));
        return;
    }

    retry_batch = std::move(batch);
}

bool CAN_Frame_Logger::write_batch(
    const std::vector<T_STORED_CAN_Frame>& batch)
{
    last_write_error_transient = false;
    if (!database.transaction())
    {
        const QSqlError error = database.lastError();
        last_write_error_transient = transient_sqlite_error(error);
        emit storage_error(error.text());
        return false;
    }

    for (const auto& epoch : pending_epochs)
        if (!write_epoch(epoch)){database.rollback();return false;}
    QSqlQuery lifecycle_savepoint(database);
    const auto savepoint = [&](const QString& sql)
    {
        if (lifecycle_savepoint.exec(sql))return true;
        last_write_error_transient = transient_sqlite_error(lifecycle_savepoint.lastError());
        emit storage_error(lifecycle_savepoint.lastError().text());
        return false;
    };
    for (auto pending = pending_lifecycles.begin(); pending != pending_lifecycles.end();)
    {
        if (!savepoint(QStringLiteral("SAVEPOINT can_lifecycle_row")))
        {database.rollback();return false;}
        bool constraint_error = false;
        if (write_lifecycle(pending->lifecycle,pending->epoch_id,pending->computer_time_ms,constraint_error))
        {
            if (!savepoint(QStringLiteral("RELEASE can_lifecycle_row")))
            {database.rollback();return false;}
            ++pending;
            continue;
        }
        if (!constraint_error ||
            !savepoint(QStringLiteral("ROLLBACK TO can_lifecycle_row")) ||
            !savepoint(QStringLiteral("RELEASE can_lifecycle_row")))
        {database.rollback();return false;}
        // Only this permanently invalid metadata row is rejected. Valid
        // metadata and RAW still share the surrounding atomic transaction;
        // later RAW rollback retains them, while BUSY never reaches this path.
        emit storage_error(QStringLiteral("CAN lifecycle rejected: SQLite constraint epoch=%1 bus=%2 event=%3 state=%4")
            .arg(pending->epoch_id).arg(pending->lifecycle.bus)
            .arg(static_cast<std::uint8_t>(pending->lifecycle.event))
            .arg(pending->lifecycle.state_flags));
        pending = pending_lifecycles.erase(pending);
    }

    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT INTO can_frames("
        "session_id,epoch_id,computer_time_ms,esp_timestamp_us,bus,sequence,"
        "can_id,flags,dlc,data,missed_before,gap_ambiguous) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)"));

    // Count known admitted frames lost after stream ingress, across any number
    // of raw-sequence wraps. Transport gaps remain lower bounds with an explicit
    // uncertainty flag. A failed transaction must not advance this baseline.
    auto committed_after_batch = persisted_sequences;
    for (const T_STORED_CAN_Frame& stored : batch)
    {
        const QByteArray data(
            reinterpret_cast<const char*>(stored.frame.data.data()),
            static_cast<qsizetype>(stored.frame.data.size()));
        quint64 persisted_missed_before = stored.missed_before;
        bool gap_ambiguous = true;
        if (stored.frame.bus < committed_after_batch.size())
        {
            T_PERSISTED_Sequence& previous =
                committed_after_batch[stored.frame.bus];
            const bool same_epoch=previous.valid && previous.epoch_id==stored.epoch_id;
            const auto& progress=stored.progress;
            if(progress.origin && progress.admitted)
            {
                const bool same_origin=previous.valid && previous.progress.origin==progress.origin
                    && previous.progress.admitted;
                const auto baseline=same_origin ? previous.progress : T_CAN_Progress{};
                if(progress.admitted>baseline.admitted
                    && progress.missing_lower_bound>=baseline.missing_lower_bound
                    && progress.ambiguities>=baseline.ambiguities) {
                    persisted_missed_before=progress.admitted-baseline.admitted-1
                        +progress.missing_lower_bound-baseline.missing_lower_bound;
                    gap_ambiguous=(previous.valid && !same_origin)
                        || progress.ambiguities!=baseline.ambiguities;
                }
            }
            else if (same_epoch && previous.sequence_bits==stored.sequence_bits)
            {
                const std::uint32_t distance = stored.sequence_bits==16
                    ? static_cast<std::uint16_t>(stored.frame.sequence-previous.sequence)
                    : stored.frame.sequence-previous.sequence;
                const std::uint32_t half_range=stored.sequence_bits==16 ? 0x8000U : 0x80000000U;
                if (distance != 0U && distance < half_range)
                    persisted_missed_before = distance - 1U;
            }
            previous.valid = true;
            previous.epoch_id = stored.epoch_id;
            previous.sequence = stored.frame.sequence;
            previous.sequence_bits=stored.sequence_bits;
            previous.progress=stored.progress;
        }

        query.bindValue(0,current_session_id);
        query.bindValue(1,static_cast<qulonglong>(stored.epoch_id));
        query.bindValue(2,stored.computer_time_ms);
        query.bindValue(3,static_cast<qulonglong>(stored.frame.timestamp_us));
        query.bindValue(4,stored.frame.bus);
        query.bindValue(5,static_cast<qulonglong>(stored.frame.sequence));
        query.bindValue(6,static_cast<qulonglong>(stored.frame.can_id));
        query.bindValue(7,stored.frame.flags);
        query.bindValue(8,stored.frame.dlc);
        query.bindValue(9,data);
        query.bindValue(
            10,static_cast<qulonglong>(persisted_missed_before));
        query.bindValue(11,gap_ambiguous ? 1 : 0);

        if (!query.exec())
        {
            database.rollback();
            const QSqlError error = query.lastError();
            last_write_error_transient = transient_sqlite_error(error);
            emit storage_error(error.text());
            return false;
        }
    }

    if (!database.commit())
    {
        const QSqlError error = database.lastError();
        database.rollback();
        last_write_error_transient = transient_sqlite_error(error);
        emit storage_error(error.text());
        return false;
    }

    persisted_sequences = committed_after_batch;
    pending_epochs.clear();
    pending_lifecycles.clear();
    return true;
}

bool CAN_Frame_Logger::migrate_schema()
{
    QSqlQuery version_query(database);
    if (!version_query.exec(QStringLiteral("PRAGMA user_version")) ||
        !version_query.next())
    {
        emit storage_error(version_query.lastError().text());
        return false;
    }

    const int current_version = version_query.value(0).toInt();
    version_query.finish();
    if (current_version > SCHEMA_VERSION)
    {
        emit storage_error(QStringLiteral("Версия SQLite новее поддерживаемой"));
        return false;
    }

    if (!database.transaction())
    {
        emit storage_error(database.lastError().text());
        return false;
    }

    bool result =
        execute(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS can_stream_epochs("
            "session_id TEXT NOT NULL,epoch_id INTEGER NOT NULL,reason TEXT NOT NULL,"
            "started_pc_ms INTEGER NOT NULL,first_bus INTEGER NOT NULL,"
            "first_timestamp_us INTEGER NOT NULL,first_sequence INTEGER NOT NULL,"
            "PRIMARY KEY(session_id,epoch_id))")) &&
        execute(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS can_frames("
            "record_id INTEGER PRIMARY KEY AUTOINCREMENT,session_id TEXT NOT NULL,"
            "epoch_id INTEGER NOT NULL,computer_time_ms INTEGER NOT NULL,"
            "esp_timestamp_us INTEGER NOT NULL,bus INTEGER NOT NULL,"
            "sequence INTEGER NOT NULL,can_id INTEGER NOT NULL,flags INTEGER NOT NULL,"
            "dlc INTEGER NOT NULL CHECK(dlc BETWEEN 0 AND 8),"
            "data BLOB NOT NULL CHECK(length(data)=8),missed_before INTEGER NOT NULL)")) &&
        execute(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS can_frames_time_index "
            "ON can_frames(computer_time_ms)")) &&
        execute(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS can_frames_bus_id_time_index "
            "ON can_frames(bus,can_id,computer_time_ms)")) &&
        execute(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS can_frames_epoch_sequence_index "
            "ON can_frames(session_id,epoch_id,bus,sequence)")) &&
        execute(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS can_tx_events("
            "event_id INTEGER PRIMARY KEY AUTOINCREMENT,session_id TEXT NOT NULL,"
            "request_id INTEGER NOT NULL,requested_pc_ms INTEGER NOT NULL,"
            "completed_pc_ms INTEGER,bus INTEGER NOT NULL,can_id INTEGER NOT NULL,"
            "flags INTEGER NOT NULL,dlc INTEGER NOT NULL CHECK(dlc BETWEEN 0 AND 8),"
            "data BLOB NOT NULL CHECK(length(data)=8),status INTEGER,"
            "esp_timestamp_us INTEGER,UNIQUE(session_id,request_id))")) &&
        execute(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS can_bus_lifecycle("
            "event_id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "session_id TEXT NOT NULL,epoch_id INTEGER NOT NULL,"
            "computer_time_ms INTEGER NOT NULL,esp_timestamp_us INTEGER NOT NULL,"
            "bus INTEGER NOT NULL CHECK(bus BETWEEN 0 AND 2),"
            "event INTEGER NOT NULL CHECK(event BETWEEN 1 AND 6),"
            "state_flags INTEGER NOT NULL CHECK(state_flags BETWEEN 0 AND 7),"
            "sequence INTEGER NOT NULL CHECK(sequence BETWEEN 0 AND 4294967295),"
            "reason INTEGER NOT NULL CHECK(reason BETWEEN 0 AND 4294967295),"
            "FOREIGN KEY(session_id,epoch_id) REFERENCES "
            "can_stream_epochs(session_id,epoch_id))")) &&
        execute(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS can_lifecycle_time_index "
            "ON can_bus_lifecycle(session_id,computer_time_ms)")) &&
        execute(QStringLiteral(
            "CREATE TRIGGER IF NOT EXISTS can_frames_validate_insert "
            "BEFORE INSERT ON can_frames BEGIN "
            "SELECT CASE WHEN NEW.bus NOT BETWEEN 0 AND 2 "
            "OR NEW.flags NOT BETWEEN 0 AND 3 "
            "OR NEW.dlc NOT BETWEEN 0 AND 8 OR length(NEW.data) != 8 "
            "OR NEW.missed_before < 0 OR NEW.sequence < 0 "
            "OR NEW.sequence > 4294967295 "
            "OR NEW.can_id < 0 OR "
            "(((NEW.flags & 1)=0) AND NEW.can_id>2047) OR "
            "(((NEW.flags & 1)!=0) AND NEW.can_id>536870911) "
            "OR NOT EXISTS(SELECT 1 FROM can_stream_epochs e "
            "WHERE e.session_id=NEW.session_id AND e.epoch_id=NEW.epoch_id) "
            "THEN RAISE(ABORT,'invalid can_frames row') END; END")) &&
        execute(QStringLiteral(
            "CREATE TRIGGER IF NOT EXISTS can_tx_validate_insert "
            "BEFORE INSERT ON can_tx_events BEGIN "
            "SELECT CASE WHEN NEW.request_id < 1 "
            "OR NEW.request_id > 4294967295 "
            "OR NEW.bus NOT BETWEEN 0 AND 1 "
            "OR NEW.flags NOT BETWEEN 0 AND 3 "
            "OR NEW.dlc NOT BETWEEN 0 AND 8 OR length(NEW.data) != 8 "
            "OR NEW.can_id < 0 OR "
            "(((NEW.flags & 1)=0) AND NEW.can_id>2047) OR "
            "(((NEW.flags & 1)!=0) AND NEW.can_id>536870911) "
            "THEN RAISE(ABORT,'invalid can_tx_events row') END; END")) &&
        execute(QStringLiteral(
            "CREATE TRIGGER IF NOT EXISTS can_tx_validate_update "
            "BEFORE UPDATE ON can_tx_events BEGIN "
            "SELECT CASE WHEN NEW.status IS NOT NULL AND "
            "NEW.status NOT BETWEEN 0 AND 15 "
            "THEN RAISE(ABORT,'invalid CAN TX status') END; END")) &&
        true;

    // v3 accepted only bus 0/1 in the can_frames trigger and lifecycle
    // table. Rebuild those schema objects transactionally; ALTER TABLE cannot
    // relax a SQLite CHECK constraint. TX deliberately remains 0/1.
    // Fresh databases were created with the v4 definitions above. Only an
    // existing v3 database needs the table rebuild.
    if (result && current_version > 0 && current_version < 4)
    {
        result =
            execute(QStringLiteral("DROP TRIGGER IF EXISTS can_frames_validate_insert")) &&
            execute(QStringLiteral("DROP INDEX IF EXISTS can_lifecycle_time_index")) &&
            execute(QStringLiteral(
                "ALTER TABLE can_bus_lifecycle RENAME TO can_bus_lifecycle_v3")) &&
            execute(QStringLiteral(
                "CREATE TABLE can_bus_lifecycle("
                "event_id INTEGER PRIMARY KEY AUTOINCREMENT,"
                "session_id TEXT NOT NULL,epoch_id INTEGER NOT NULL,"
                "computer_time_ms INTEGER NOT NULL,esp_timestamp_us INTEGER NOT NULL,"
                "bus INTEGER NOT NULL CHECK(bus BETWEEN 0 AND 2),"
                "event INTEGER NOT NULL CHECK(event BETWEEN 1 AND 6),"
                "state_flags INTEGER NOT NULL CHECK(state_flags BETWEEN 0 AND 7),"
                "sequence INTEGER NOT NULL CHECK(sequence BETWEEN 0 AND 4294967295),"
                "reason INTEGER NOT NULL CHECK(reason BETWEEN 0 AND 4294967295),"
                "FOREIGN KEY(session_id,epoch_id) REFERENCES "
                "can_stream_epochs(session_id,epoch_id))")) &&
            execute(QStringLiteral(
                "INSERT INTO can_bus_lifecycle("
                "event_id,session_id,epoch_id,computer_time_ms,esp_timestamp_us,bus,"
                "event,state_flags,sequence,reason) "
                "SELECT event_id,session_id,epoch_id,computer_time_ms,esp_timestamp_us,bus,"
                "event,state_flags,sequence,reason FROM can_bus_lifecycle_v3")) &&
            execute(QStringLiteral("DROP TABLE can_bus_lifecycle_v3")) &&
            execute(QStringLiteral(
                "CREATE INDEX can_lifecycle_time_index "
                "ON can_bus_lifecycle(session_id,computer_time_ms)")) &&
            execute(QStringLiteral(
                "CREATE TRIGGER can_frames_validate_insert "
                "BEFORE INSERT ON can_frames BEGIN "
                "SELECT CASE WHEN NEW.bus NOT BETWEEN 0 AND 2 "
                "OR NEW.flags NOT BETWEEN 0 AND 3 "
                "OR NEW.dlc NOT BETWEEN 0 AND 8 OR length(NEW.data) != 8 "
                "OR NEW.missed_before < 0 OR NEW.sequence < 0 "
                "OR NEW.sequence > 4294967295 "
                "OR NEW.can_id < 0 OR "
                "(((NEW.flags & 1)=0) AND NEW.can_id>2047) OR "
                "(((NEW.flags & 1)!=0) AND NEW.can_id>536870911) "
                "OR NOT EXISTS(SELECT 1 FROM can_stream_epochs e "
                "WHERE e.session_id=NEW.session_id AND e.epoch_id=NEW.epoch_id) "
                "THEN RAISE(ABORT,'invalid can_frames row') END; END"));
    }

    if(result) {
        // Additive migration: old raw rows keep their bytes and default to
        // uncertain. Use triggers for new writes to avoid a full-table CHECK
        // scan while adding the column to a large existing capture database.
        QSqlQuery columns(database);
        result=columns.exec(QStringLiteral("PRAGMA table_info(can_frames)"));
        bool has_ambiguity=false;
        while(result && columns.next())has_ambiguity|=columns.value(1).toString()==QStringLiteral("gap_ambiguous");
        columns.finish();
        if(result && !has_ambiguity)
            result=execute(QStringLiteral("ALTER TABLE can_frames ADD COLUMN gap_ambiguous INTEGER NOT NULL DEFAULT 1"));
        if(result)result=
            execute(QStringLiteral("CREATE TRIGGER IF NOT EXISTS can_frames_gap_insert BEFORE INSERT ON can_frames "
                "WHEN NEW.gap_ambiguous NOT IN (0,1) BEGIN SELECT RAISE(ABORT,'invalid gap ambiguity'); END")) &&
            execute(QStringLiteral("CREATE TRIGGER IF NOT EXISTS can_frames_gap_update BEFORE UPDATE ON can_frames "
                "WHEN NEW.gap_ambiguous NOT IN (0,1) BEGIN SELECT RAISE(ABORT,'invalid gap ambiguity'); END"));
    }
    if(result){
        QSqlQuery columns(database);result=columns.exec("PRAGMA table_info(can_tx_events)");QStringList names;
        while(result&&columns.next())names.append(columns.value(1).toString());
        columns.finish();
        const QList<QPair<QString,QString>> additions={{"source","INTEGER"},{"client_generation","TEXT"},{"client_request_id","TEXT"},
            {"normalized_outcome","INTEGER"},{"raw_usb_code","INTEGER"},{"reason","TEXT"}};
        for(const auto& column:additions)if(result&&!names.contains(column.first))
            result=execute("ALTER TABLE can_tx_events ADD COLUMN "+column.first+" "+column.second);
        if(result)result=execute("DROP TRIGGER IF EXISTS can_tx_validate_insert")&&execute(
            "CREATE TRIGGER can_tx_validate_insert BEFORE INSERT ON can_tx_events BEGIN "
            "SELECT CASE WHEN NEW.request_id<1 OR NEW.request_id>4294967295 OR NEW.bus NOT BETWEEN 0 AND 2 "
            "OR NEW.flags NOT BETWEEN 0 AND 3 OR NEW.dlc NOT BETWEEN 0 AND 8 OR length(NEW.data)!=8 "
            "OR NEW.can_id<0 OR (((NEW.flags&1)=0) AND NEW.can_id>2047) "
            "OR (((NEW.flags&1)!=0) AND NEW.can_id>536870911) THEN RAISE(ABORT,'invalid CAN TX row') END; END");
        if(result)result=execute("CREATE TABLE IF NOT EXISTS can_tx_audit("
            "event_id INTEGER PRIMARY KEY AUTOINCREMENT,session_id TEXT NOT NULL,request_id INTEGER,"
            "source INTEGER NOT NULL,client_generation TEXT NOT NULL,client_request_id TEXT NOT NULL,host_token TEXT NOT NULL,"
            "phase INTEGER NOT NULL CHECK(phase BETWEEN 0 AND 2),outcome INTEGER NOT NULL CHECK(outcome BETWEEN 0 AND 4),"
            "raw_usb_code INTEGER CHECK(raw_usb_code BETWEEN 0 AND 255),reason TEXT NOT NULL,pc_ms INTEGER NOT NULL,"
            "bus INTEGER NOT NULL,can_id INTEGER NOT NULL,flags INTEGER NOT NULL,dlc INTEGER NOT NULL,data BLOB NOT NULL,"
            "esp_timestamp_us INTEGER NOT NULL,tx_buffer INTEGER NOT NULL)");
    }
    if (result)
        result = execute(QStringLiteral("PRAGMA user_version=6"));

    if (!result)
    {
        database.rollback();
        return false;
    }

    if (!database.commit())
    {
        emit storage_error(database.lastError().text());
        database.rollback();
        return false;
    }

    return true;
}

bool CAN_Frame_Logger::execute(const QString& sql)
{
    QSqlQuery query(database);
    if (query.exec(sql))return true;
    emit storage_error(query.lastError().text());
    return false;
}

bool CAN_Frame_Logger::write_epoch(const T_CAN_STREAM_Epoch& epoch)
{
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT INTO can_stream_epochs("
        "session_id,epoch_id,reason,started_pc_ms,first_bus,"
        "first_timestamp_us,first_sequence) VALUES(?,?,?,?,?,?,?) "
        "ON CONFLICT(session_id,epoch_id) DO UPDATE SET reason=excluded.reason,"
        "started_pc_ms=excluded.started_pc_ms,first_bus=excluded.first_bus,"
        "first_timestamp_us=excluded.first_timestamp_us,first_sequence=excluded.first_sequence"));
    query.addBindValue(current_session_id);
    query.addBindValue(static_cast<qulonglong>(epoch.epoch_id));
    query.addBindValue(epoch_reason(epoch.reason));
    query.addBindValue(epoch.computer_time_ms);
    query.addBindValue(epoch.first_bus);
    query.addBindValue(static_cast<qulonglong>(epoch.first_timestamp_us));
    query.addBindValue(static_cast<qulonglong>(epoch.first_sequence));
    if (query.exec())return true;
    last_write_error_transient = transient_sqlite_error(query.lastError());
    emit storage_error(QStringLiteral("CAN epoch %1: %2").arg(epoch.epoch_id).arg(query.lastError().text()));
    return false;
}

QString CAN_Frame_Logger::epoch_reason(T_CAN_EPOCH_REASON reason) const
{
    switch (reason)
    {
    case T_CAN_EPOCH_REASON::INITIAL:        return QStringLiteral("INITIAL");
    case T_CAN_EPOCH_REASON::RECONNECT:      return QStringLiteral("RECONNECT");
    case T_CAN_EPOCH_REASON::REBOOT:         return QStringLiteral("REBOOT");
    case T_CAN_EPOCH_REASON::SEQUENCE_RESET: return QStringLiteral("SEQUENCE_RESET");
    case T_CAN_EPOCH_REASON::OUTAGE:         return QStringLiteral("OUTAGE");
    case T_CAN_EPOCH_REASON::RECOVERY:       return QStringLiteral("RECOVERY");
    }
    return QStringLiteral("UNKNOWN");
}
