#include "canlogrecorder.h"
#include "monotonicclock.h"

#include <QDateTime>

bool CanLogRecorder::start(const QString &path)
{
    if (!stop()) return false;
    error_.clear();
    file_.setFileName(path);
    if (!file_.open(QIODevice::WriteOnly | QIODevice::Text)) {
        error_ = file_.errorString();
        return false;
    }
    epochUs_ = quint64(QDateTime::currentMSecsSinceEpoch()) * 1000;
    startMonotonicUs_ = hostMonotonicUs();
    elapsed_.start();
    frameCount_ = 0;
    csv_ = path.endsWith(".csv", Qt::CaseInsensitive);
    csvBaseUs_ = 0;
    lastCsvTimeUs_ = 0;
    pending_ = csv_ ? QByteArray("Time Stamp,ID,Extended,Dir,Bus,LEN,D1,D2,D3,D4,D5,D6,D7,D8,RTR\n") :
        QByteArray::number(epochUs_ / 1000000) + '.' +
        QByteArray::number(epochUs_ % 1000000).rightJustified(6, '0') +
        " CXX EngineCAN USB Protocol V2 capture\n";
    return writeHeader();
}

bool CanLogRecorder::writeHeader()
{
    if (flush()) return true;
    file_.close();
    pending_.clear();
    frameCount_ = 0;
    return false;
}

bool CanLogRecorder::stop()
{
    if (!file_.isOpen()) return true;
    const bool okay = flush();
    file_.close();
    pending_.clear();
    return okay;
}

quint64 CanLogRecorder::nowUs() const
{
    return epochUs_ + hostMonotonicUs() - startMonotonicUs_;
}

bool CanLogRecorder::appendRx(const UsbCanFrame &frame)
{
    const quint64 timestampUs = frame.arrivalMonotonicUs >= startMonotonicUs_ && frame.arrivalMonotonicUs != 0
        ? epochUs_ + frame.arrivalMonotonicUs - startMonotonicUs_
        : (frame.arrivalEpochUs ? frame.arrivalEpochUs : nowUs());
    if (!append(timestampUs, true, frame.id, frame.flags,
                (frame.flags & 2) ? QByteArray() : frame.data, frame.bus, frame.dlc)) return false;
    if (csv_) return pending_.size() < 65536 || flush();
    pending_ += QByteArray::number(timestampUs / 1000000) + '.' +
        QByteArray::number(timestampUs % 1000000).rightJustified(6, '0') +
        " CEV ENGINECAN_RX seq=" + QByteArray::number(frame.sequence) +
        " delta_ms=" + QByteArray::number(frame.deltaTimeMs) +
        " flags=0x" + QByteArray::number(frame.flags, 16).toUpper().rightJustified(2, '0') +
        " dlc=" + QByteArray::number(frame.dlc) + '\n';
    return pending_.size() < 65536 || flush();
}

bool CanLogRecorder::appendTx(quint32 canId, const QByteArray &canData, quint8 bus)
{
    return append(nowUs(), false, canId, 0, canData, bus, quint8(canData.size()));
}

bool CanLogRecorder::append(quint64 timestampUs, bool received, quint32 canId, quint8 flags,
                            const QByteArray &data, quint8 bus, quint8 dlc)
{
    if (!file_.isOpen() || data.size() > 8 || dlc > 8 ||
        ((flags & 2) == 0 && data.size() != dlc)) {
        error_ = QStringLiteral("Файл записи не открыт или кадр некорректен");
        return false;
    }
    if (csv_) {
        if (!csvBaseUs_ && timestampUs > 1000000000000ULL) csvBaseUs_ = timestampUs;
        const quint64 relativeUs = csvBaseUs_ ?
            (timestampUs >= csvBaseUs_ ? timestampUs - csvBaseUs_ : 0) : timestampUs;
        const quint64 csvTimeUs = qMax(relativeUs, lastCsvTimeUs_);
        lastCsvTimeUs_ = csvTimeUs;
        QByteArray line = QByteArray::number(csvTimeUs) + ',' +
            QByteArray::number(canId, 16).toUpper().rightJustified(8, '0') + ',' +
            ((flags & 1) ? "true," : "false,") + (received ? "Rx," : "Tx,") +
            QByteArray::number(bus + 1) + ',' + QByteArray::number(dlc);
        for (int i = 0; i < 8; ++i) {
            line += ',';
            if (i < data.size()) line += QByteArray::number(quint8(data[i]), 16).toUpper().rightJustified(2, '0');
        }
        line += (flags & 2) ? ",true\n" : ",false\n";
        pending_ += line;
        ++frameCount_;
        return pending_.size() < 65536 || flush();
    }
    QByteArray line = QByteArray::number(timestampUs / 1000000) + '.' +
        QByteArray::number(timestampUs % 1000000).rightJustified(6, '0');
    line += ' ';
    line += QByteArray::number(bus + 1);
    line += received ? 'R' : 'T';
    line += flags & 1 ? "29 " : "11 ";
    line += QByteArray::number(canId, 16).toUpper().rightJustified(8, '0');
    line += ' ';
    for (const char byte : data) {
        line += QByteArray::number(quint8(byte), 16).toUpper().rightJustified(2, '0');
        line += ' ';
    }
    line += '\n';
    pending_ += line;
    ++frameCount_;
    return pending_.size() < 65536 || flush();
}

bool CanLogRecorder::flush()
{
    if (!file_.isOpen()) {
        error_ = QStringLiteral("Файл записи не открыт");
        return false;
    }
    if (!pending_.isEmpty()) {
        const qint64 written = file_.write(pending_);
        if (written > 0) pending_.remove(0, written);
        if (!pending_.isEmpty()) {
            error_ = file_.errorString();
            return false;
        }
        pending_.clear();
    }
    if (!file_.flush()) {
        error_ = file_.errorString();
        return false;
    }
    error_.clear();
    return true;
}
