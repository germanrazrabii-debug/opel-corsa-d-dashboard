#ifndef CANLOGRECORDER_H
#define CANLOGRECORDER_H

#include "usbv2link.h"

#include <QElapsedTimer>
#include <QFile>
#include <QString>

class CanLogRecorder final
{
public:
    bool start(const QString &path);
    bool stop();
    bool isRecording() const { return file_.isOpen(); }
    QString path() const { return file_.fileName(); }
    QString errorString() const { return error_; }
    quint64 nowUs() const;
    bool appendRx(const UsbCanFrame &frame);
    bool appendTx(quint32 canId, const QByteArray &canData, quint8 bus = 0);
    bool appendTx(const UsbCanFrame &frame) { return append(nowUs(),false,frame.id,frame.flags,frame.data,frame.bus,frame.dlc); }
    bool flush();
    quint64 frameCount() const { return frameCount_; }

private:
    bool writeHeader();
    bool append(quint64 timestampUs, bool received, quint32 canId, quint8 flags,
                const QByteArray &data, quint8 bus, quint8 dlc);
    QFile file_;
    QString error_;
    QElapsedTimer elapsed_;
    quint64 epochUs_ = 0;
    quint64 startMonotonicUs_ = 0;
    quint64 frameCount_ = 0;
    QByteArray pending_;
    bool csv_ = false;
    quint64 csvBaseUs_ = 0;
    quint64 lastCsvTimeUs_ = 0;
};

#endif // CANLOGRECORDER_H
