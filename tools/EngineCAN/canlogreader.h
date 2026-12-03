#ifndef CANLOGREADER_H
#define CANLOGREADER_H

#include "usbv2link.h"
#include <QString>
#include <QVector>

struct CanLogReadResult {
    QVector<UsbCanFrame> frames;
    quint64 totalFrames = 0;
    quint64 rejectedRows = 0;
    quint64 firstRejectedLine = 0;
    QString error;
};

class CanLogReader final {
public:
    static CanLogReadResult read(const QString &path, qsizetype limit = 500000);
};

#endif
