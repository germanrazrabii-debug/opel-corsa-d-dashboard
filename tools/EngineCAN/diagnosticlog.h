#ifndef DIAGNOSTICLOG_H
#define DIAGNOSTICLOG_H

#include <QElapsedTimer>
#include <QFile>
#include <QJsonObject>
#include <QMutex>
#include <QString>

class DiagnosticLog final
{
public:
    static DiagnosticLog &instance();
    bool start();
    void stop();
    void write(const QString &category, const QString &event,
               const QJsonObject &details = {}, const QString &level = QStringLiteral("info"));
    QString path() const;
    QString error() const;

private:
    DiagnosticLog() = default;
    bool startInDirectory(const QString &directory);
    bool rotateIfNeeded(qint64 incomingBytes);
    bool openFile();
    qint64 repairTail();
    void writeLocked(const QString &category, const QString &event,
                     const QJsonObject &details, const QString &level, int lockWaitMs = 50);

    mutable QMutex mutex_;
    QFile file_;
    QElapsedTimer clock_;
    QString sessionId_;
    QString error_;
    bool started_ = false;
    quint64 droppedEvents_ = 0;
    quint64 unconfirmedEvents_ = 0;
};

#endif // DIAGNOSTICLOG_H
