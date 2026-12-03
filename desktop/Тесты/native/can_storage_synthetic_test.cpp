#include "storage/can_frame_logger.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QThread>

#include <functional>
#include <iostream>

namespace {
bool expect(bool condition, const char* message)
{
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

bool spinUntil(const std::function<bool()>& condition, int timeoutMs = 1500)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeoutMs)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    return condition();
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir temporary;
    bool ok = expect(temporary.isValid(), "temporary directory");
    if (!ok) return 1;

    const QString databasePath = temporary.filePath("can.sqlite");
    BOUNDED_Ring<T_STORED_CAN_Frame> ring(4);
    CAN_Frame_Logger logger(&ring);
    QStringList errors;
    QObject::connect(&logger, &CAN_Frame_Logger::storage_error,
                     [&errors](const QString& error) { errors.push_back(error); });
    logger.start(databasePath, "usb-v2-test");
    ok &= expect(logger.ready(), "CAN logger starts");

    T_CAN_STREAM_Epoch epoch;
    epoch.epoch_id = 1;
    epoch.computer_time_ms = 100;
    epoch.first_bus = 2;
    logger.register_epoch(epoch);

    T_CAN_BUS_Lifecycle lifecycle;
    lifecycle.bus = 2;
    lifecycle.timestamp_us = 1000;
    logger.register_bus_lifecycle(lifecycle, epoch.epoch_id, 101);

    T_STORED_CAN_Frame stored;
    stored.epoch_id = epoch.epoch_id;
    stored.computer_time_ms = 102;
    stored.frame.bus = 2;
    stored.frame.can_id = 0x123;
    stored.frame.sequence = 7;
    stored.frame.timestamp_us = 1001;
    stored.frame.dlc = 1;
    stored.frame.data[0] = 0xAA;
    ring.push_drop_oldest(stored);

    const QString connection = "can-storage-read";
    QSqlDatabase database = QSqlDatabase::addDatabase("QSQLITE", connection);
    database.setDatabaseName(databasePath);
    ok &= expect(database.open(), "read database opens");
    ok &= expect(spinUntil([&database]
    {
        QSqlQuery query(database);
        return query.exec("SELECT COUNT(*) FROM can_frames WHERE bus=2") &&
               query.next() && query.value(0).toInt() == 1;
    }), "bus2 frame persists");

    QSqlQuery query(database);
    ok &= expect(query.exec("SELECT COUNT(*) FROM can_bus_lifecycle WHERE bus=2") &&
                 query.next() && query.value(0).toInt() == 1,
                 "bus2 lifecycle persists");
    ok &= expect(query.exec("PRAGMA user_version") && query.next() &&
                 query.value(0).toInt() == 6, "schema migrated to v6");
    ok &= expect(errors.isEmpty(), "bus2 storage reports no errors");

    logger.stop();
    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection);
    return ok ? 0 : 1;
}
