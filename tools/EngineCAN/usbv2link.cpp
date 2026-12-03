#include "usbv2link.h"
#include "monotonicclock.h"
#include "obdcatalog.h"
#include "projectpaths.h"

#include <QtGlobal>
#include <QDateTime>
#include <QSettings>
#include <QRandomGenerator>
#include <QLockFile>

namespace {
QString correlationKey(quint64 boot, quint64 token)
{
    return QStringLiteral("%1/%2/next")
        .arg(boot, 16, 16, QLatin1Char('0'))
        .arg(token, 16, 16, QLatin1Char('0'));
}

QString correlationStorePath()
{
    // Portable state belongs beside EngineCAN.exe, never in the Windows registry.
    return engineCanDataDirectory() + QStringLiteral("/EngineCAN_txids.ini");
}
}

UsbV2Link::UsbV2Link(QObject *parent, quint8 expectedRole)
    : QObject(parent), expectedRole_(expectedRole)
{
    healthWatchdog_.setInterval(250);
    connect(&healthWatchdog_, &QTimer::timeout, this, &UsbV2Link::updateTxAvailability);
    healthWatchdog_.start();
    connect(&port_, &QSerialPort::readyRead, this, &UsbV2Link::readAvailable);
    connect(&port_, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError error) {
        if (error == QSerialPort::NoError) return;
        const QString message = port_.errorString();
        if (error == QSerialPort::ResourceError || error == QSerialPort::DeviceNotFoundError) close();
        emit errorOccurred(message);
    });
}

quint16 UsbV2Link::u16(const char *p)
{
    const auto *b = reinterpret_cast<const quint8 *>(p);
    return quint16(b[0]) | (quint16(b[1]) << 8);
}

quint32 UsbV2Link::u32(const char *p)
{
    const auto *b = reinterpret_cast<const quint8 *>(p);
    return quint32(b[0]) | (quint32(b[1]) << 8) | (quint32(b[2]) << 16) | (quint32(b[3]) << 24);
}

quint64 UsbV2Link::u64(const char *p)
{
    quint64 result = 0;
    for (int i = 0; i < 8; ++i) result |= quint64(quint8(p[i])) << (8 * i);
    return result;
}

void UsbV2Link::put32(QByteArray &data, int offset, quint32 value)
{
    for (int i = 0; i < 4; ++i) data[offset + i] = char(value >> (8 * i));
}

void UsbV2Link::put64(QByteArray &data, int offset, quint64 value)
{
    for (int i = 0; i < 8; ++i) data[offset + i] = char(value >> (8 * i));
}

quint32 UsbV2Link::crc32(const QByteArray &data, int length)
{
    quint32 crc = 0xFFFFFFFFU;
    for (int i = 0; i < length; ++i) {
        crc ^= quint8(data[i]);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
    }
    return crc ^ 0xFFFFFFFFU;
}

void UsbV2Link::resetSession()
{
    if (ready_ || sequenceGaps_ || parserErrors_ || hasSequence_[0] || hasSequence_[1] || hasSequence_[2])
        emit sessionEnding(sequenceGaps_, parserErrors_);
    buffer_.clear();
    for (bool &seen : hasSequence_) seen = false;
    sequenceGaps_ = 0;
    parserErrors_ = 0;
    bootEpoch_ = 0;
    sessionToken_ = 0;
    nextCorrelation_ = 0;
    capabilities_ = 0;
    recentTx_.clear();
    healthSeen_ = false;
    healthFlags_ = 0;
    healthClock_.invalidate();
    for (int bus = 0; bus < 3; ++bus) {
        busHealthSeen_[bus] = false;
        busHealthFlags_[bus] = 0;
        busHealthClock_[bus].invalidate();
    }
    if (ready_) { ready_ = false; emit readyChanged(false); }
    updateTxAvailability();
}

void UsbV2Link::updateTxAvailability()
{
    const bool available = canTransmit();
    if (available != txAvailable_) {
        txAvailable_ = available;
        emit txAvailabilityChanged(available);
    }
    for (quint8 bus = 0; bus < 3; ++bus) {
        const bool healthy = busHealthy(bus);
        if (healthy != busAvailable_[bus]) {
            busAvailable_[bus] = healthy;
            emit busAvailabilityChanged(bus, healthy);
        }
    }
}

bool UsbV2Link::open(const QString &portName)
{
    close();
    port_.setPortName(portName);
    port_.setBaudRate(1000000);
    port_.setDataBits(QSerialPort::Data8);
    port_.setParity(QSerialPort::NoParity);
    port_.setStopBits(QSerialPort::OneStop);
    port_.setFlowControl(QSerialPort::NoFlowControl);
    if (!port_.open(QIODevice::ReadWrite)) {
        emit errorOccurred(port_.errorString());
        return false;
    }
    return true;
}

void UsbV2Link::close()
{
    if (port_.isOpen()) port_.close();
    resetSession();
}

void UsbV2Link::readAvailable()
{
    ingestWireBytes(port_.readAll());
}

void UsbV2Link::ingestWireBytes(const QByteArray &bytes)
{
    buffer_.append(bytes);
    if (buffer_.size() > 1024 * 1024) {
        parserErrors_ += buffer_.size() - 4096;
        buffer_.remove(0, buffer_.size() - 4096);
    }
    parseBuffer();
}

void UsbV2Link::parseBuffer()
{
    while (!buffer_.isEmpty()) {
        const quint8 magic = quint8(buffer_[0]);
        if (magic != 0xA6 && magic != 0xA7) {
            buffer_.remove(0, 1);
            ++parserErrors_;
            continue;
        }
        const bool can = magic == 0xA6;
        if (buffer_.size() < (can ? 24 : 4)) return;
        const int payloadSize = can ? 0 : u16(buffer_.constData() + 2);
        if (!can && payloadSize > 96) {
            buffer_.remove(0, 1);
            ++parserErrors_;
            continue;
        }
        const int total = can ? 24 : 8 + payloadSize;
        if (buffer_.size() < total) return;
        const quint8 header = quint8(buffer_[1]);
        const int type = (header >> 4) & 7;
        const int role = (header >> 2) & 3;
        const int bus = header & 3;
        const bool validBus = !can && type == 1 ? bus == 0 :
            (role == 1 ? bus == 0 : (bus == 1 || bus == 2));
        const bool validSource = role == expectedRole_ && validBus;
        if (!can && type == 1 && (header >> 7) == 1 && (role == 1 || role == 2) && role != expectedRole_ &&
            u32(buffer_.constData() + total - 4) == crc32(buffer_, total - 4)) {
            emit errorOccurred(QStringLiteral("%1: обнаружена ESP32-%2 вместо ESP32-%3; поменяйте COM-порты местами")
                .arg(port_.portName()).arg(role == 1 ? "A" : "B").arg(expectedRole_ == 1 ? "A" : "B"));
        }
        if ((header >> 7) != 1 || !validSource ||
            (can ? type != 2 : type < 1 || type > 6 || type == 2) ||
            u32(buffer_.constData() + total - 4) != crc32(buffer_, total - 4)) {
            buffer_.remove(0, 1);
            ++parserErrors_;
            continue;
        }
        if (can) {
            UsbCanFrame frame;
            frame.arrivalEpochUs = quint64(QDateTime::currentMSecsSinceEpoch()) * 1000;
            frame.arrivalMonotonicUs = hostMonotonicUs();
            frame.bus = quint8(bus);
            frame.sequence = u16(buffer_.constData() + 2);
            frame.deltaTimeMs = u16(buffer_.constData() + 4);
            frame.id = u32(buffer_.constData() + 6);
            frame.flags = quint8(buffer_[10]);
            frame.dlc = quint8(buffer_[11]);
            const bool extended = (frame.flags & 1) != 0;
            bool valid = (frame.flags & ~3U) == 0 && frame.dlc <= 8 &&
                frame.id <= (extended ? 0x1FFFFFFFU : 0x7FFU);
            for (int i = frame.dlc; i < 8; ++i) valid = valid && buffer_[12 + i] == 0;
            if (frame.flags & 2) for (int i = 0; i < 8; ++i) valid = valid && buffer_[12 + i] == 0;
            if (valid) {
                frame.data = buffer_.mid(12, frame.dlc);
                if (hasSequence_[bus]) {
                    const quint16 gap = quint16(frame.sequence - lastSequence_[bus]);
                    if (gap > 1 && gap < 0x8000) sequenceGaps_ += gap - 1;
                }
                hasSequence_[bus] = true;
                lastSequence_[bus] = frame.sequence;
                emit canFrameReceived(frame);
            } else ++parserErrors_;
        } else {
            handleControl(header, buffer_.mid(4, payloadSize));
        }
        buffer_.remove(0, total);
    }
}

void UsbV2Link::handleControl(quint8 header, const QByteArray &payload)
{
    const int type = (header >> 4) & 7;
    if (type == 1) {
        const bool high = expectedRole_ == 1;
        if (payload.size() != (high ? 37 : 42) ||
            (high ? u32(payload.constData()) != 0x10FU :
                (u32(payload.constData()) != 0x20FU && u32(payload.constData()) != 0x60FU)) ||
            quint8(payload[28]) != (high ? 0x01 : 0x06) ||
            quint8(payload[29]) != (high ? 1 : 2) ||
            u16(payload.constData() + 30) != 200 ||
            quint8(payload[32]) != (high ? 0 : 1) ||
            u32(payload.constData() + 33) != (high ? 500000U : 95238U) ||
            (!high && (quint8(payload[37]) != 2 ||
                        u32(payload.constData() + 38) != 33333U))) return;
        const quint64 boot = u64(payload.constData() + 4);
        const quint64 token = u64(payload.constData() + 12);
        if (ready_ && (boot != bootEpoch_ || token != sessionToken_)) {
            for (bool &seen : hasSequence_) seen = false;
            ready_ = false;
            healthSeen_ = false;
            healthClock_.invalidate();
            for (int bus = 0; bus < 3; ++bus) {
                busHealthSeen_[bus] = false;
                busHealthClock_[bus].invalidate();
            }
            updateTxAvailability();
            emit readyChanged(false);
            emit errorOccurred("ESP32-A перезапущен: остановите текущий опрос и запись.");
        }
        if (!ready_ || boot != bootEpoch_ || token != sessionToken_) {
            QLockFile lock(correlationStorePath() + QStringLiteral(".reserve.lock"));
            if (!lock.tryLock(1000)) {
                emit errorOccurred("Хранилище номеров TX занято; передача заблокирована.");
                return;
            }
            QSettings ids(correlationStorePath(), QSettings::IniFormat);
            const QString key = correlationKey(boot, token);
            bool valid = false;
            quint64 next = ids.value(key).toULongLong(&valid);
            if (!valid) {
                if (ids.contains(key)) {
                    emit errorOccurred("Повреждено сохранённое состояние TX; передача заблокирована.");
                    return;
                }
                next = (quint64(QRandomGenerator::system()->generate()) & 0x7FFFFFFFU) + 1U;
                ids.setValue(key, next);
                ids.sync();
            }
            if (ids.status() != QSettings::NoError || next == 0 || next > 0xFFFFFFFFULL) {
                emit errorOccurred("Не удалось зарезервировать уникальный номер TX; передача заблокирована.");
                return;
            }
            nextCorrelation_ = next;
        }
        bootEpoch_ = boot;
        sessionToken_ = token;
        capabilities_ = u32(payload.constData());
        if (!ready_) emit helloReceived(expectedRole_, boot);
        if (!ready_) { ready_ = true; emit readyChanged(true); }
        updateTxAvailability();
    } else if (type == 4 && payload.size() == 20 && payload[6] == 0 && payload[7] == 0) {
        UsbTxResult result;
        result.bus = header & 3;
        result.correlationId = u32(payload.constData());
        result.resultCode = quint8(payload[4]);
        result.rawCode=result.resultCode;
        result.outcome=result.resultCode==0?1:result.resultCode==5?4:result.resultCode<=6?2:3;
        result.id = u32(payload.constData() + 8);
        result.deviceTimestampUs = u64(payload.constData() + 12);
        if(result.resultCode==0&&((result.bus==2&&quint8(payload[5])!=0xff)||(result.bus!=2&&quint8(payload[5])>2))){++parserErrors_;return;}
        if (result.correlationId) emit txResultReceived(result);
    } else if (type == 5 && (payload.size() == 84 || payload.size() == 52)) {
        if (quint8(payload[0]) == (payload.size() == 84 ? 2 : 1) &&
            payload[2] == 0 && payload[3] == 0) {
            const quint8 bus = header & 3;
            busHealthFlags_[bus] = quint8(payload[1]);
            busHealthSeen_[bus] = true;
            busHealthClock_[bus].restart();
            updateTxAvailability();
            if ((header & 3) == 0) {
                healthFlags_ = quint8(payload[1]);
                healthSeen_ = true;
                healthClock_.restart();
                updateTxAvailability();
            }
            emit healthReceived(u32(payload.constData() + 4), u32(payload.constData() + 8), u32(payload.constData() + 12));
            emit busHealthReceived(bus, u32(payload.constData() + 4),
                                   u32(payload.constData() + 8), u32(payload.constData() + 12));
            emit healthDiagnosticsReceived(bus, u32(payload.constData() + 16),
                u32(payload.constData() + 44), payload.size() == 84,
                payload.size() == 84 ? u32(payload.constData() + 52) : 0,
                payload.size() == 84 ? u32(payload.constData() + 80) : 0);
            QVector<quint32> fields;
            fields.reserve((payload.size() - 4) / 4);
            for (int offset = 4; offset < payload.size(); offset += 4)
                fields.append(u32(payload.constData() + offset));
            emit healthFieldsReceived(bus, quint8(payload[1]), fields);
        }
    } else if (type == 6 && payload.size() == 20 &&
               quint8(payload[0]) >= 1 && quint8(payload[0]) <= 6) {
        emit lifecycleReceived(quint8(payload[0]), quint8(payload[1]));
        // A lifecycle transition invalidates the previous health snapshot.
        // Only a later HEALTH can reopen the TX gate.
        healthSeen_ = false;
        healthFlags_ = quint8(payload[1]);
        busHealthSeen_[header & 3] = false;
        updateTxAvailability();
    }
}

quint32 UsbV2Link::sendObdRequest(const QByteArray &payload, quint32 canId)
{
    if (!canTransmit() || !isReadOnlyObdPayload(payload) ||
        (canId != 0x7DF && canId != 0x7E0)) return 0;
    QByteArray canData(8, 0);
    canData[0] = char(payload.size());
    for (int i = 0; i < payload.size(); ++i) canData[i + 1] = payload[i];
    return sendCanFrame(canData, canId);
}

quint32 UsbV2Link::sendFlowControl()
{
    if (!canTransmit()) return 0;
    return sendCanFrame(QByteArray::fromHex("3000000000000000"), 0x7E0);
}

quint32 UsbV2Link::sendCanFrame(const QByteArray &canData, quint32 canId)
{
    if (!canTransmit() || canData.size() != 8 || (canId != 0x7DF && canId != 0x7E0)) return 0;
    UsbCanFrame frame; frame.id = canId; frame.dlc = 8; frame.data = canData;
    return sendRawFrame(frame);
}

bool UsbV2Link::canTransmitRaw(quint8 bus) const
{
    return port_.isOpen() && ready_ && bus < 3 && busHealthy(bus) && busHealthFlags_[bus] == 0x05 &&
        (capabilities_ & (0x100U << bus)) &&
        (expectedRole_ == 1 ? bus == 0 : (bus == 1 || bus == 2));
}

quint32 UsbV2Link::sendRawFrame(const UsbCanFrame &frame)
{
    if (!canTransmitRaw(frame.bus)) return 0;
    // A firmware retains its whitelist. B 2.1 advertises raw TX for both buses.
    if (expectedRole_ == 1 && (frame.bus != 0 || frame.flags || frame.dlc != 8 ||
        (frame.id != 0x7DF && frame.id != 0x7E0))) return 0;
    if (encodeRawFrame(frame, 1, bootEpoch_, sessionToken_).isEmpty()) return 0;
    if (!txClock_.isValid()) txClock_.start();
    const auto now = txClock_.elapsed();
    while (!recentTx_.isEmpty() && now - recentTx_.front() >= 1000) recentTx_.removeFirst();
    if (recentTx_.size() >= 7) return 0;
    if (nextCorrelation_ == 0 || nextCorrelation_ > 0xFFFFFFFFULL) return 0;
    QLockFile lock(correlationStorePath() + QStringLiteral(".reserve.lock"));
    if (!lock.tryLock(1000)) return 0;
    QSettings ids(correlationStorePath(), QSettings::IniFormat);
    const QString key = correlationKey(bootEpoch_, sessionToken_);
    bool valid = false;
    const quint64 stored = ids.value(key).toULongLong(&valid);
    if (!valid || stored != nextCorrelation_) return 0;
    ids.setValue(key, nextCorrelation_ + 1);
    ids.sync();
    if (ids.status() != QSettings::NoError) return 0;
    const quint32 correlation = quint32(nextCorrelation_++);
    const QByteArray record = encodeRawFrame(frame, correlation, bootEpoch_, sessionToken_);
    if (port_.write(record) != record.size()) return 0;
    recentTx_.append(now);
    return correlation;
}

QByteArray UsbV2Link::encodeRawFrame(const UsbCanFrame &frame, quint32 correlation, quint64 boot, quint64 token)
{
    if (!correlation || frame.bus > 2 || frame.dlc > 8 || (frame.flags & ~3U) ||
        frame.id > ((frame.flags & 1) ? 0x1FFFFFFFU : 0x7FFU) ||
        frame.data.size() != frame.dlc) return {};
    if (frame.flags & 2) for (char b : frame.data) if (b) return {};
    QByteArray record(42, 0);
    record[0] = char(0xA7); record[1] = char(0xB0 | frame.bus); record[2] = 34;
    put32(record, 4, correlation); put64(record, 8, boot); put64(record, 16, token);
    put32(record, 24, frame.id); record[28] = char(frame.flags); record[29] = char(frame.dlc);
    for (int i=0;i<frame.data.size();++i) record[30+i] = frame.data[i];
    put32(record,38,crc32(record,38)); return record;
}

QByteArray UsbV2Link::makeObdTxRequest(const QByteArray &payload, quint32 canId,
                                       quint32 correlation, quint64 bootEpoch, quint64 sessionToken)
{
    if (payload.isEmpty() || payload.size() > 7 || correlation == 0 ||
        (canId != 0x7DF && canId != 0x7E0)) return {};
    QByteArray canData(8, 0);
    canData[0] = char(payload.size());
    for (int i = 0; i < payload.size(); ++i) canData[i + 1] = payload[i];
    return makeRawTxRequest(canData, canId, correlation, bootEpoch, sessionToken);
}

QByteArray UsbV2Link::makeRawTxRequest(const QByteArray &canData, quint32 canId,
                                      quint32 correlation, quint64 bootEpoch, quint64 sessionToken)
{
    if (canData.size() != 8 || correlation == 0 ||
        (canId != 0x7DF && canId != 0x7E0)) return {};
    QByteArray record(42, 0);
    record[0] = char(0xA7);
    record[1] = char(0xB0);
    record[2] = 34;
    put32(record, 4, correlation);
    put64(record, 8, bootEpoch);
    put64(record, 16, sessionToken);
    put32(record, 24, canId);
    record[29] = 8;
    for (int i = 0; i < 8; ++i) record[30 + i] = canData[i];
    put32(record, 38, crc32(record, 38));
    return record;
}
