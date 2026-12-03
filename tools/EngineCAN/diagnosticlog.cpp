#include "diagnosticlog.h"
#include "projectpaths.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QMutexLocker>
#include <QUuid>

namespace {
constexpr qint64 maxFileBytes = 10LL * 1024 * 1024;
constexpr int backupCount = 4;
}

DiagnosticLog &DiagnosticLog::instance()
{
    static DiagnosticLog log;
    return log;
}

bool DiagnosticLog::start()
{
    return startInDirectory(engineCanDataDirectory() + QStringLiteral("/diagnostics"));
}

bool DiagnosticLog::startInDirectory(const QString &directory)
{
    QMutexLocker lock(&mutex_);
    if (started_) return error_.isEmpty();
    file_.setFileName(QDir(directory).filePath(QStringLiteral("enginecan.jsonl")));
    sessionId_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    clock_.start();
    droppedEvents_ = 0;
    unconfirmedEvents_ = 0;
    error_.clear();
    started_ = true;
    // Each operation retries opening the file, including after a temporary startup failure.
    if (!QDir().mkpath(directory) || !engineCanOutputPath(file_.fileName())) {
        error_ = QStringLiteral("Папка диагностики недоступна внутри EngineCAN: %1").arg(directory);
        return false;
    }
    QLockFile diskLock(file_.fileName() + QStringLiteral(".lock"));
    if (!diskLock.tryLock(50)) {
        error_ = QStringLiteral("Диагностический файл занят другим процессом");
        return false;
    }
    const bool opened = openFile();
    file_.close();
    return opened;
}

void DiagnosticLog::stop()
{
    QMutexLocker lock(&mutex_);
    if (!started_) return;
    writeLocked(QStringLiteral("app"), QStringLiteral("stop"), {}, QStringLiteral("info"), 1000);
    started_ = false;
}

bool DiagnosticLog::openFile()
{
    if (file_.open(QIODevice::ReadWrite)) return true;
    error_ = file_.errorString();
    return false;
}

qint64 DiagnosticLog::repairTail()
{
    const qint64 size = file_.size();
    if (size == 0) return 0;
    if (!file_.seek(size - 1)) return -1;
    const QByteArray last = file_.read(1);
    if (last.size() != 1) return -1;
    if (last[0] == '\n') return 0;
    qint64 position = size;
    qint64 keep = 0;
    while (position > 0) {
        const qint64 begin = qMax<qint64>(0, position - 4096);
        if (!file_.seek(begin)) return -1;
        const QByteArray block = file_.read(position - begin);
        if (block.size() != position - begin) return -1;
        const qsizetype newline = block.lastIndexOf('\n');
        if (newline >= 0) { keep = begin + newline + 1; break; }
        position = begin;
    }
    return file_.resize(keep) ? size - keep : -1;
}

bool DiagnosticLog::rotateIfNeeded(qint64 incomingBytes)
{
    if (file_.size() + incomingBytes <= maxFileBytes) return true;
    file_.close();
    const QString base = file_.fileName();
    const QString oldest = base + QStringLiteral(".%1").arg(backupCount);
    if (QFile::exists(oldest) && !QFile::remove(oldest)) {
        error_ = QStringLiteral("Не удалось удалить архив диагностики: %1").arg(oldest);
        return false;
    }
    for (int i = backupCount - 1; i >= 1; --i) {
        const QString oldName = base + QStringLiteral(".%1").arg(i);
        if (QFile::exists(oldName) && !QFile::rename(oldName, base + QStringLiteral(".%1").arg(i + 1))) {
            error_ = QStringLiteral("Не удалось переместить диагностический файл: %1").arg(oldName);
            return false;
        }
    }
    if (QFile::exists(base) && !QFile::rename(base, base + QStringLiteral(".1"))) {
        error_ = QStringLiteral("Не удалось ротировать диагностический файл: %1").arg(base);
        return false;
    }
    return openFile();
}

void DiagnosticLog::write(const QString &category, const QString &event,
                          const QJsonObject &details, const QString &level)
{
    QMutexLocker lock(&mutex_);
    if (started_) writeLocked(category, event, details, level);
}

void DiagnosticLog::writeLocked(const QString &category, const QString &event,
                                const QJsonObject &details, const QString &level, int lockWaitMs)
{
    const QString directory = QFileInfo(file_.fileName()).absolutePath();
    if (!QDir().mkpath(directory) || !engineCanOutputPath(file_.fileName())) {
        error_ = QStringLiteral("Папка диагностики недоступна внутри EngineCAN: %1").arg(directory);
        ++droppedEvents_;
        return;
    }
    // No handle remains open after unlocking: another instance may rotate the shared file.
    QLockFile diskLock(file_.fileName() + QStringLiteral(".lock"));
    if (!diskLock.tryLock(lockWaitMs)) {
        error_ = QStringLiteral("Диагностический файл занят другим процессом");
        ++droppedEvents_;
        return;
    }
    if (!openFile()) { ++droppedEvents_; return; }
    const qint64 repaired = repairTail();
    if (repaired < 0) {
        error_ = file_.errorString();
        file_.close();
        ++droppedEvents_;
        return;
    }
    QJsonObject record = details;
    record.insert(QStringLiteral("utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    record.insert(QStringLiteral("elapsed_ms"), clock_.elapsed());
    record.insert(QStringLiteral("session"), sessionId_);
    record.insert(QStringLiteral("pid"), qint64(QCoreApplication::applicationPid()));
    record.insert(QStringLiteral("level"), level);
    record.insert(QStringLiteral("category"), category);
    record.insert(QStringLiteral("event"), event);
    if (repaired) record.insert(QStringLiteral("repaired_tail_bytes"), repaired);
    if (droppedEvents_) record.insert(QStringLiteral("events_dropped_before"), QString::number(droppedEvents_));
    if (unconfirmedEvents_)
        record.insert(QStringLiteral("events_unconfirmed_before"), QString::number(unconfirmedEvents_));
    QByteArray line = QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
    if (line.size() > maxFileBytes) {
        error_ = QStringLiteral("Событие диагностики превышает лимит файла");
        file_.close();
        ++droppedEvents_;
        return;
    }
    if (!rotateIfNeeded(line.size())) { file_.close(); ++droppedEvents_; return; }
    if (!file_.seek(file_.size())) {
        error_ = file_.errorString();
        ++droppedEvents_;
    } else if (file_.write(line) != line.size() || !file_.flush()) {
        error_ = file_.errorString();
        ++unconfirmedEvents_;
    } else {
        error_.clear();
        droppedEvents_ = 0;
        unconfirmedEvents_ = 0;
    }
    file_.close();
}

QString DiagnosticLog::path() const
{
    QMutexLocker lock(&mutex_);
    return file_.fileName();
}

QString DiagnosticLog::error() const
{
    QMutexLocker lock(&mutex_);
    return error_;
}
