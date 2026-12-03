#include "canlogreader.h"

#include <QFile>
#include <limits>

namespace {
bool validId(const UsbCanFrame &f) { return f.id <= ((f.flags & 1) ? 0x1FFFFFFFU : 0x7FFU); }

bool boolean(const QByteArray &text, bool &value)
{
    const auto normalized = text.trimmed().toLower();
    if (normalized == "true") { value = true; return true; }
    if (normalized == "false") { value = false; return true; }
    return false;
}

bool csvFrame(const QByteArray &line, bool hasRtr, UsbCanFrame &f)
{
    auto cells = line.split(',');
    if (cells.size() == (hasRtr ? 16 : 15) && cells.last().trimmed().isEmpty())
        cells.removeLast();
    if (cells.size() != (hasRtr ? 15 : 14)) return false;
    bool ok = false;
    f.arrivalEpochUs = cells[0].toULongLong(&ok);
    if (!ok) return false;
    f.id = cells[1].toUInt(&ok, 16);
    if (!ok) return false;
    bool extended = false;
    if (!boolean(cells[2], extended)) return false;
    f.flags = extended ? 1 : 0;
    if (hasRtr) {
        bool rtr = false;
        if (!boolean(cells[14], rtr)) return false;
        if (rtr) f.flags |= 2;
    }
    if (!validId(f) || cells[3].trimmed().toLower() != "rx") return false;
    const int bus = cells[4].toInt(&ok);
    if (!ok || bus < 1 || bus > 3) return false;
    f.bus = quint8(bus - 1);
    const int dlc = cells[5].toInt(&ok);
    if (!ok || dlc < 0 || dlc > 8) return false;
    f.dlc = quint8(dlc);
    for (int i = 0; i < 8; ++i) {
        const QByteArray cell = cells[6 + i].trimmed();
        if (i >= dlc || (f.flags & 2)) {
            if (!cell.isEmpty() && cell != "00" && cell != "0") return false;
            continue;
        }
        if (cell.isEmpty() || cell.size() > 2) return false;
        const int byte = cell.toInt(&ok, 16);
        if (!ok || byte < 0 || byte > 255) return false;
        f.data.append(char(byte));
    }
    return true;
}

bool crtdFrame(const QByteArray &line, UsbCanFrame &f, bool &rx)
{
    const auto words = line.simplified().split(' ');
    if (words.size() < 3 || words.size() > 11 || words[1].size() != 4) return false;
    const auto time = words[0].split('.');
    if (time.size() != 2 || time[1].isEmpty() || time[1].size() > 6) return false;
    bool ok = false;
    const quint64 sec = time[0].toULongLong(&ok);
    if (!ok || sec > (std::numeric_limits<quint64>::max() - 999999) / 1000000) return false;
    const quint64 us = time[1].leftJustified(6, '0').toULongLong(&ok);
    if (!ok || us >= 1000000) return false;
    f.arrivalEpochUs = sec * 1000000 + us;
    const int bus = words[1].left(1).toInt(&ok);
    if (!ok || bus < 1 || bus > 3) return false;
    f.bus = quint8(bus - 1);
    if (words[1][1] != 'R' && words[1][1] != 'T') return false;
    rx = words[1][1] == 'R';
    const auto format = words[1].mid(2, 2);
    if (format != "11" && format != "29") return false;
    f.flags = format == "29" ? 1 : 0;
    if (words[2].isEmpty() || words[2].size() > 8) return false;
    f.id = words[2].toUInt(&ok, 16);
    if (!ok || !validId(f)) return false;
    for (int i = 3; i < words.size(); ++i) {
        if (words[i].isEmpty() || words[i].size() > 2) return false;
        const int byte = words[i].toInt(&ok, 16);
        if (!ok || byte < 0 || byte > 255) return false;
        f.data.append(char(byte));
    }
    f.dlc = quint8(f.data.size());
    return true;
}
}

CanLogReadResult CanLogReader::read(const QString &path, qsizetype limit)
{
    CanLogReadResult result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        result.error = file.errorString();
        return result;
    }
    const bool csv = path.endsWith(".csv", Qt::CaseInsensitive);
    bool hasRtr = false;
    if (csv) {
        const QByteArray header = file.readLine(4097).trimmed();
        const QByteArray base = "Time Stamp,ID,Extended,Dir,Bus,LEN,D1,D2,D3,D4,D5,D6,D7,D8";
        if (header != base && header != base + ",RTR") {
            result.error = "Неизвестный формат CSV. Нужны колонки Time Stamp,ID,Extended,Dir,Bus,LEN,D1..D8[,RTR].";
            return result;
        }
        hasRtr = header.endsWith(",RTR");
    }
    quint64 lastCrtdTime = 0;
    UsbCanFrame lastCrtdFrame;
    bool lastCrtdPresent = false;
    bool lastCrtdStored = false;
    quint64 lineNumber = csv ? 1 : 0;
    while (!file.atEnd()) {
        ++lineNumber;
        const auto reject = [&] {
            if (result.rejectedRows == 0) result.firstRejectedLine = lineNumber;
            ++result.rejectedRows;
        };
        const auto rejectMetadata = [&] {
            reject();
            if (lastCrtdPresent) {
                if (lastCrtdStored && !result.frames.isEmpty()) result.frames.removeLast();
                --result.totalFrames;
                lastCrtdPresent = false;
                lastCrtdStored = false;
            }
        };
        QByteArray line = file.readLine(4097);
        if (!line.endsWith('\n') && !file.atEnd()) {
            while (!line.endsWith('\n') && !file.atEnd()) line = file.readLine(4097);
            reject();
            continue;
        }
        line = line.trimmed();
        if (line.isEmpty()) continue;
        if (csv) {
            const auto cells = line.split(',');
            if (cells.size() >= (hasRtr ? 15 : 14) && cells[3].trimmed().toLower() == "tx")
                continue;
        }
        if (!csv && line.contains(" CXX ")) {
            lastCrtdPresent = false;
            lastCrtdStored = false;
            continue;
        }
        if (!csv && line.contains(" CEV ENGINECAN_RX ")) {
            if (!lastCrtdPresent) { reject(); continue; }
            const int flagsAt = line.indexOf(" flags=0x");
            const int dlcAt = line.indexOf(" dlc=");
            if (flagsAt < 0 || dlcAt < 0) { rejectMetadata(); continue; }
            const auto time = line.left(line.indexOf(' ')).split('.');
            bool timeOkay = false;
            const quint64 sec = time.size() == 2 ? time[0].toULongLong(&timeOkay) : 0;
            if (!timeOkay || sec > (std::numeric_limits<quint64>::max() - 999999) / 1000000 ||
                time[1].size() != 6) { rejectMetadata(); continue; }
            const quint64 us = time[1].toULongLong(&timeOkay);
            if (!timeOkay || sec * 1000000 + us != lastCrtdTime) {
                rejectMetadata();
                continue;
            }
            bool ok = false;
            const quint32 flags = line.mid(flagsAt + 9, 2).toUInt(&ok, 16);
            if (!ok || flags > 3) { rejectMetadata(); continue; }
            const int dlc = line.mid(dlcAt + 5).toInt(&ok);
            if (!ok || dlc < 0 || dlc > 8 || lastCrtdFrame.arrivalEpochUs != lastCrtdTime ||
                ((flags & 1) != (lastCrtdFrame.flags & 1)) ||
                ((flags & 2) == 0 && dlc != lastCrtdFrame.data.size()) ||
                ((flags & 2) != 0 && !lastCrtdFrame.data.isEmpty())) {
                rejectMetadata();
                continue;
            }
            if (lastCrtdStored) {
                result.frames.last().flags = quint8(flags);
                result.frames.last().dlc = quint8(dlc);
            }
            lastCrtdPresent = false;
            lastCrtdStored = false;
            continue;
        }
        // Optional EngineCAN metadata is associated only with the immediately preceding RX row.
        if (!csv) { lastCrtdPresent = false; lastCrtdStored = false; }
        UsbCanFrame frame;
        bool rx = true;
        if (!(csv ? csvFrame(line, hasRtr, frame) : crtdFrame(line, frame, rx))) {
            reject();
            continue;
        }
        if (!rx) continue;
        ++result.totalFrames;
        lastCrtdTime = frame.arrivalEpochUs;
        lastCrtdFrame = frame;
        lastCrtdPresent = !csv;
        lastCrtdStored = result.frames.size() < limit;
        if (lastCrtdStored) result.frames.append(frame);
    }
    if (result.totalFrames == 0) result.error = "В файле не найдено корректных CAN RX кадров.";
    return result;
}
