#include "startup_log.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QTextStream>

namespace
{
constexpr qint64 MAX_STARTUP_LOG_BYTES = 512 * 1024;
constexpr qint64 RETAINED_STARTUP_LOG_BYTES = 256 * 1024;
}

void STARTUP_LOG::write(const QString& message)
{
    static QMutex mutex;
    const QMutexLocker locker(&mutex);
    const QString directory = QDir(
        QCoreApplication::applicationDirPath()).filePath(
            QStringLiteral("logs"));
    QDir().mkpath(directory);
    QFile file(QDir(directory).filePath(QStringLiteral("startup.log")));
    if (!file.open(QIODevice::ReadWrite | QIODevice::Text))
        return;

    if (file.size() > MAX_STARTUP_LOG_BYTES)
    {
        const qint64 offset = qMax<qint64>(
            0,file.size() - RETAINED_STARTUP_LOG_BYTES);
        file.seek(offset);
        QByteArray retained = file.readAll();
        const qsizetype first_newline = retained.indexOf('\n');
        if (first_newline >= 0)
            retained.remove(0,first_newline + 1);
        file.resize(0);
        file.write(retained);
    }
    file.seek(file.size());

    QTextStream stream(&file);
    stream << QDateTime::currentDateTime().toString(Qt::ISODateWithMs)
           << QStringLiteral(" | ") << message << Qt::endl;
}
