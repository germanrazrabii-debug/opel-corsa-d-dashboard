#include "protocol/coder.h"
#include "state/device_registry.h"
#include "storage/disk_logger.h"

#include <telemetry_ids.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMetaObject>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <cstdint>
#include <functional>
#include <iostream>
#include <vector>

namespace
{
struct T_EXPECTED_Record
{
    T_Packet packet;
    qint64 program_time_ms = 0;
    QString value_text;
};

bool expect(bool condition,const char* message)
{
    if (!condition)std::cerr << "FAIL: " << message << '\n';
    return condition;
}

bool spin_until(const std::function<bool()>& condition,int timeout_ms = 1000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeout_ms)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        QThread::msleep(1);
    }
    return condition();
}

QByteArray packet_bytes(const T_Packet& packet)
{
    if (packet.value.empty())return QByteArray("");
    return QByteArray(
        reinterpret_cast<const char*>(packet.value.data()),
        static_cast<qsizetype>(packet.value.size()));
}

void close_connection(QSqlDatabase& database,const QString& name)
{
    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(name);
}
}

int main(int argc,char** argv)
{
    QCoreApplication application(argc,argv);
    bool ok = true;

    QTemporaryDir temporary_directory;
    ok &= expect(temporary_directory.isValid(),"temporary SQLite directory");
    if (!ok)return 1;

    const QString database_path =
        temporary_directory.filePath(QStringLiteral("telemetry.sqlite"));
    const QString session_id =
        QUuid::createUuid().toString(QUuid::WithoutBraces);

    QThread storage_thread;
    DISK_Logger* logger = new DISK_Logger;
    logger->moveToThread(&storage_thread);
    QObject::connect(
        &storage_thread,&QThread::finished,logger,&QObject::deleteLater);
    storage_thread.start();

    bool started = false;
    QMetaObject::invokeMethod(
        logger,
        [logger,database_path,session_id,&started]()
        {
            logger->start(database_path,session_id);
            started = logger->ready();
        },
        Qt::BlockingQueuedConnection);
    ok &= expect(started,"telemetry logger starts in storage thread");

    bool storage_write_started = false;
    bool main_thread_heartbeat = false;
    quint64 dropped_records = 0;
    QStringList storage_errors;
    QObject::connect(
        logger,&DISK_Logger::storage_write_started,
        &application,
        [&storage_write_started](quint64)
        {
            storage_write_started = true;
        });
    QObject::connect(
        logger,&DISK_Logger::storage_records_dropped,
        &application,
        [&dropped_records](quint64 count)
        {
            dropped_records += count;
        });
    QObject::connect(
        logger,&DISK_Logger::storage_error,
        &application,
        [&storage_errors](const QString& error)
        {
            storage_errors.push_back(error);
        });

    constexpr int packet_count = 256;
    std::vector<T_EXPECTED_Record> expected;
    expected.reserve(packet_count + 2);
    for (int index = 0; index < packet_count; ++index)
    {
        const int value = index - 128;
        expected.push_back({
            CODER::create_packet(
                TelemetryIds::WIFI_RSSI,static_cast<std::int32_t>(value)),
            1000 + index,
            QString::number(value)});
    }
    T_Packet event_packet;
    event_packet.id = TelemetryIds::TRACK_CHANGED;
    expected.push_back({event_packet,1999,QStringLiteral("<event>")});
    expected.push_back({
        CODER::create_packet(
            TelemetryIds::WIFI_RSSI,static_cast<std::int32_t>(777)),
        2000,
        QStringLiteral("777")});

    const QString lock_connection_name =
        QStringLiteral("telemetry_lock_%1").arg(
            QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase lock_database = QSqlDatabase::addDatabase(
        QStringLiteral("QSQLITE"),lock_connection_name);
    lock_database.setDatabaseName(database_path);
    ok &= expect(lock_database.open(),"test writer-lock database opens");

    if (ok)
    {
        QSqlQuery lock_query(lock_database);
        bool lock_held = lock_query.exec(QStringLiteral("BEGIN IMMEDIATE"));
        ok &= expect(lock_held,"test writer lock acquired");

        QElapsedTimer enqueue_timer;
        enqueue_timer.start();
        for (const T_EXPECTED_Record& record : expected)
        {
            ok &= expect(
                logger->enqueue(
                    T_CLIENT::CAN,record.packet,record.program_time_ms),
                "telemetry packet accepted into queue");
        }
        ok &= expect(enqueue_timer.elapsed() < 250,
                     "GUI-side enqueue is not blocked by SQLite writer lock");

        QTimer::singleShot(1,&application,[&main_thread_heartbeat]()
        {
            main_thread_heartbeat = true;
        });
        ok &= expect(
            spin_until([&storage_write_started,&main_thread_heartbeat]
            {
                return storage_write_started && main_thread_heartbeat;
            }),
            "worker reaches SQLite write while main event loop remains responsive");

        if (lock_held)
            ok &= expect(lock_query.exec(QStringLiteral("COMMIT")),
                         "test writer lock released");
    }

    close_connection(lock_database,lock_connection_name);

    QMetaObject::invokeMethod(
        logger,&DISK_Logger::stop,Qt::BlockingQueuedConnection);
    storage_thread.quit();
    storage_thread.wait();
    QCoreApplication::processEvents(QEventLoop::AllEvents,50);
    ok &= expect(storage_errors.isEmpty(),"happy-path telemetry storage has no errors");
    ok &= expect(dropped_records == 0,"happy-path telemetry storage drops no records");

    const QString read_connection_name =
        QStringLiteral("telemetry_read_%1").arg(
            QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase read_database = QSqlDatabase::addDatabase(
        QStringLiteral("QSQLITE"),read_connection_name);
    read_database.setDatabaseName(database_path);
    ok &= expect(read_database.open(),"read-back database opens");

    if (ok)
    {
        QSqlQuery session_query(read_database);
        session_query.prepare(QStringLiteral(
            "SELECT COUNT(*) FROM sessions WHERE session_id=?"));
        session_query.addBindValue(session_id);
        ok &= expect(session_query.exec() && session_query.next() &&
                     session_query.value(0).toInt() == 1,
                     "persisted telemetry session");

        QSqlQuery query(read_database);
        ok &= expect(query.exec(QStringLiteral(
            "SELECT session_id,computer_time_ms,program_time_ms,client,"
            "packet_id,value_text,value_raw,value_raw IS NULL "
            "FROM telemetry_packets ORDER BY record_id")),
            "read persisted telemetry rows");

        int index = 0;
        while (ok && query.next())
        {
            ok &= expect(index < static_cast<int>(expected.size()),
                         "no unexpected persisted telemetry row");
            if (!ok)break;

            const T_EXPECTED_Record& record =
                expected[static_cast<std::size_t>(index)];
            ok &= expect(query.value(0).toString() == session_id,
                         "persisted telemetry session id");
            ok &= expect(query.value(1).toLongLong() > 0,
                         "persisted telemetry computer time");
            ok &= expect(query.value(2).toLongLong() == record.program_time_ms,
                         "persisted telemetry program time");
            ok &= expect(query.value(3).toString() == CLIENTS::name(T_CLIENT::CAN),
                         "persisted telemetry client");
            ok &= expect(query.value(4).toUInt() == record.packet.id,
                         "persisted telemetry packet id");
            ok &= expect(query.value(5).toString() == record.value_text,
                         "persisted telemetry text value");
            ok &= expect(query.value(6).toByteArray() == packet_bytes(record.packet),
                         "persisted telemetry raw value");
            ok &= expect(!query.value(7).toBool(),
                         "empty telemetry event remains a BLOB, not SQL NULL");
            ++index;
        }
        ok &= expect(index == static_cast<int>(expected.size()),
                     "shutdown drains every queued telemetry packet");
    }

    close_connection(read_database,read_connection_name);
    if (ok)std::cout << "telemetry storage synthetic tests passed\n";
    return ok ? 0 : 1;
}
