#include "usb_serial_worker.h"

#include <QByteArray>
#include <QDateTime>

#include <algorithm>

UsbSerialWorker::UsbSerialWorker(QString portName, QObject* parent)
    : QObject(parent), portName_(std::move(portName))
{
    writeRateClock_.start();
    serial_ = new QSerialPort(this);
    serial_->setPortName(portName_);
    // Both 2026-09-23 production images use 1 Mbaud; role is bound by HELLO.
    serial_->setBaudRate(kRuntimeBaud);
    serial_->setDataBits(QSerialPort::Data8);
    serial_->setParity(QSerialPort::NoParity);
    serial_->setStopBits(QSerialPort::OneStop);
    serial_->setFlowControl(QSerialPort::NoFlowControl);
    writable_ = [this] { return serial_->isOpen(); };
    writer_ = [this](const QByteArray& bytes) { return serial_->write(bytes); };
    connect(serial_, &QSerialPort::readyRead,
            this, &UsbSerialWorker::readAvailable);
    connect(serial_, &QSerialPort::bytesWritten,
            this, [this](qint64) { flushWrites(); });
    connect(serial_, &QSerialPort::errorOccurred,
            this, [this](QSerialPort::SerialPortError error)
    {
        if (error == QSerialPort::NoError) return;
        emit warning(portName_, serial_->errorString());
    });
    expiryTimer_ = new QTimer(this);
    expiryTimer_->setInterval(50);
    connect(expiryTimer_, &QTimer::timeout,
            this, &UsbSerialWorker::expireParsers);
    rxDiagnosticTimer_ = new QTimer(this);
    rxDiagnosticTimer_->setInterval(10000);
    connect(rxDiagnosticTimer_, &QTimer::timeout,
            this, &UsbSerialWorker::publishRxDiagnostics);
}

bool UsbSerialWorker::openRuntimePort()
{
    if (serial_->isOpen()) serial_->close();
    hasHello_ = false;
    hello_ = {};
    receiveBuffer_.clear();
    controlByteTimes_.clear();
    controlBytesInWindow_ = 0;
    controlBudgetViolated_ = false;
    streamFaulted_ = false;
    rxForwarded_.fill(0);
    rxDroppedNoHello_ = rxDroppedRole_ = rxBadA6_ = junkBytes_ = 0;
    rxBytes_ = 0;
    rxDiscardedHealthBudget_ = 0;
    rxDiscardedRepeatHelloBudget_ = 0;
    rxAdmittedControlBursts_ = 0;
    clock_.start();
    if (!serial_->setBaudRate(kRuntimeBaud) || !serial_->open(QIODevice::ReadWrite))
        return false;
    activeBaud_ = kRuntimeBaud;
    expiryTimer_->start();
    rxDiagnosticTimer_->start();
    emit opened(portName_);
    return true;
}

void UsbSerialWorker::start()
{
    if (serial_->isOpen()) return;
    if (!openRuntimePort())
    {
        emit warning(portName_, QStringLiteral("open failed at 1 Mbaud: %1")
                     .arg(serial_->errorString()));
    }
}

void UsbSerialWorker::stop()
{
    if (serial_->isOpen()) publishRxDiagnostics();
    rxDiagnosticTimer_->stop();
    expiryTimer_->stop();
    hasHello_ = false;
    hello_ = {};
    receiveBuffer_.clear();
    if(writeActive_)rejectWrite(writeCorrelation_,QStringLiteral("worker_stopped"),writeMadeProgress_);
    for(const auto& pending:std::as_const(writeQueue_))rejectWrite(pending.correlation,QStringLiteral("worker_stopped_before_write"),false);
    outstanding_.clear();
    writeQueue_.clear();
    writeInFlight_.clear();
    writeActive_ = false;
    writeFailures_ = 0;
    controlByteTimes_.clear();
    controlBytesInWindow_ = 0;
    controlBudgetViolated_ = false;
    streamFaulted_ = false;
    if (serial_->isOpen()) serial_->close();
    emit closed(portName_);
}

void UsbSerialWorker::sendTx(const usbv2::TxRequest& request)
{
    if (!writable_())
    {
        rejectWrite(request.correlation,QStringLiteral("USB port is not open"),false);
        return;
    }
    if (!hasHello_)
    {
        rejectWrite(request.correlation,QStringLiteral("USB device HELLO not received"),false);
        return;
    }
    std::array<std::uint8_t, usbv2::kControlMaxSize> wire{};
    std::size_t size = 0;
    if (!usbv2::encodeTxRequest(request, hello_, wire, size))
    {
        rejectWrite(request.correlation,QStringLiteral("USB TX request is not authorized"),false);
        return;
    }
    if(outstanding_.contains(request.correlation)){emit warning(portName_,"duplicate outstanding correlation");return;}
    if(outstanding_.size()>=64){rejectWrite(request.correlation,"worker_credit_exhausted",false);return;}
    outstanding_.insert(request.correlation,request);
    writeControl(wire, size, request.correlation);
}

void UsbSerialWorker::readAvailable()
{
    const QByteArray bytes = serial_->readAll();
    const qint64 now = clock_.elapsed();
    for (const auto byte : bytes)
        ingestByte(static_cast<std::uint8_t>(byte), now);
}

void UsbSerialWorker::expireParsers()
{
    expireReceive(clock_.elapsed());
}

bool UsbSerialWorker::expireReceive(qint64 nowMs)
{
    if (receiveBuffer_.isEmpty() ||
        nowMs - receiveStartedMs_ <= usbv2::kIncompleteTimeoutMs)
        return false;
    if (hasHello_ &&
        static_cast<std::uint8_t>(receiveBuffer_.front()) == usbv2::kControlMagic)
    {
        failProtocolStream(QStringLiteral("incomplete A7 control timed out"));
        return true;
    }
    receiveBuffer_.clear();
    return false;
}

void UsbSerialWorker::ingestByte(std::uint8_t byte, qint64 nowMs)
{
    if (streamFaulted_) return;
    ++rxBytes_;
    if (expireReceive(nowMs)) return;
    if (receiveBuffer_.isEmpty()) receiveStartedMs_ = nowMs;
    receiveBuffer_.append(static_cast<char>(byte));
    for (;;)
    {
        while (!receiveBuffer_.isEmpty() &&
               static_cast<std::uint8_t>(receiveBuffer_.front()) != usbv2::kCanMagic &&
               static_cast<std::uint8_t>(receiveBuffer_.front()) != usbv2::kControlMagic)
        {
            ++junkBytes_;
            receiveBuffer_.remove(0, 1);
        }
        if (receiveBuffer_.isEmpty()) return;
        const auto* data = reinterpret_cast<const std::uint8_t*>(receiveBuffer_.constData());
        if (data[0] == usbv2::kCanMagic)
        {
            if (receiveBuffer_.size() < static_cast<qsizetype>(usbv2::kCanRxSize)) return;
            usbv2::CanRx frame;
            if (usbv2::decodeCanRx(data, usbv2::kCanRxSize, frame))
            {
                receiveBuffer_.remove(0, static_cast<qsizetype>(usbv2::kCanRxSize));
                if (hasHello_ && frame.role == hello_.role)
                {
                    ++rxForwarded_[frame.bus];
                    emit frameReceived(portName_, frame);
                }
                else if (!hasHello_) ++rxDroppedNoHello_;
                else ++rxDroppedRole_;
            }
            else
            {
                ++rxBadA6_;
                receiveBuffer_.remove(0, 1);
            }
        }
        else
        {
            if (receiveBuffer_.size() < static_cast<qsizetype>(usbv2::kControlHeaderSize)) return;
            const std::uint8_t packed = data[1];
            const std::uint8_t type = (packed >> 4) & 7;
            const std::uint16_t payload =
                static_cast<std::uint16_t>(data[2]) |
                (static_cast<std::uint16_t>(data[3]) << 8);
            if ((packed >> 7) != usbv2::kVersion ||
                type == 0 || type == 2 || type > 6 ||
                ((packed >> 2) & 3) > 2 || (packed & 3) > 2 ||
                payload > usbv2::kControlMaxPayload)
            {
                if (hasHello_)
                {
                    failProtocolStream(QStringLiteral("malformed A7 control header"));
                    return;
                }
                receiveBuffer_.remove(0, 1);
                continue;
            }
            const qsizetype total = static_cast<qsizetype>(8 + payload);
            if (receiveBuffer_.size() < total) return;
            usbv2::Control control;
            if (usbv2::decodeControl(data, static_cast<std::size_t>(total), control))
            {
                receiveBuffer_.remove(0, total);
                handleControl(control);
            }
            else
            {
                if (hasHello_)
                {
                    failProtocolStream(QStringLiteral("A7 control CRC or framing failure"));
                    return;
                }
                receiveBuffer_.remove(0, 1);
            }
        }
        receiveStartedMs_ = nowMs;
    }
}

void UsbSerialWorker::failProtocolStream(const QString& reason)
{
    streamFaulted_ = true;
    receiveBuffer_.clear();
    expiryTimer_->stop();
    rxDiagnosticTimer_->stop();
    publishRxDiagnostics();
    failWrites(reason);
}

void UsbSerialWorker::publishRxDiagnostics()
{
    emit diagnostic(portName_,
        QStringLiteral("A6/10s rx_bytes=%1 forwarded bus0=%2 bus1=%3 bus2=%4 "
                       "dropped_no_hello=%5 dropped_role=%6 bad_a6=%7 junk_bytes=%8 "
                       "discarded_health_budget=%9 discarded_repeat_hello_budget=%10 "
                       "admitted_control_arrival_bursts=%11")
            .arg(rxBytes_).arg(rxForwarded_[0]).arg(rxForwarded_[1])
            .arg(rxForwarded_[2]).arg(rxDroppedNoHello_).arg(rxDroppedRole_)
            .arg(rxBadA6_).arg(junkBytes_).arg(rxDiscardedHealthBudget_)
            .arg(rxDiscardedRepeatHelloBudget_).arg(rxAdmittedControlBursts_));
    rxForwarded_.fill(0);
    rxDroppedNoHello_ = rxDroppedRole_ = rxBadA6_ = junkBytes_ = 0;
    rxBytes_ = 0;
    rxDiscardedHealthBudget_ = 0;
    rxDiscardedRepeatHelloBudget_ = 0;
    rxAdmittedControlBursts_ = 0;
}

void UsbSerialWorker::handleControl(const usbv2::Control& control)
{
    if(control.type==usbv2::Type::TxResult){
        usbv2::TxResult result;
        if(!hasHello_||control.role!=hello_.role||!(hello_.availableBusMask&(1U<<control.bus))
            ||!usbv2::decodeTxResult(control,result))return;
    }
    // USB V2's 200 wire-byte budget is charged when the device enqueues a
    // control, not when the host receives it. Arrival-time bunching is not
    // proof of a device violation. Host TX_REQUEST has its separate 7/s gate.
    if (!admitIncomingControl(8 + control.payloadLength, &control)) return;
    if (control.type == usbv2::Type::Hello)
    {
        usbv2::Hello hello;
        if (!usbv2::decodeHello(control, hello))
        {
            emit warning(portName_, QStringLiteral("invalid HELLO"));
            return;
        }
        if (activeBaud_ != kRuntimeBaud)
        {
            emit warning(portName_, QStringLiteral("HELLO received outside the 1-Mbaud runtime"));
            return;
        }
        const auto& previous = hasHello_ ? hello_ : lastSession_;
        if((hasHello_||hasLastSession_)&&(hello.bootEpoch!=previous.bootEpoch||hello.sessionToken!=previous.sessionToken||hello.hardwareId!=previous.hardwareId)) {
            if(writeActive_)rejectWrite(writeCorrelation_,"session_changed_during_write",writeMadeProgress_);
            for(const auto& pending:std::as_const(writeQueue_))rejectWrite(pending.correlation,"session_changed_before_write",false);
            writeQueue_.clear();writeInFlight_.clear();writeActive_=false;outstanding_.clear();
        }
        hello_ = hello;
        lastSession_ = hello;
        hasLastSession_ = true;
        hasHello_ = true;
        emit helloReceived(portName_, hello);
        return;
    }
    if (control.type == usbv2::Type::TxResult)
    {
        usbv2::TxResult result;
        if (hasHello_ && control.role==hello_.role && (hello_.availableBusMask&(1U<<control.bus)) && usbv2::decodeTxResult(control, result)) {
            if(matchingResult(control))outstanding_.remove(result.correlation);
            emit txResultReceived(portName_, result);
        } else
            emit warning(portName_, QStringLiteral("invalid TX_RESULT"));
        return;
    }
    if (control.type == usbv2::Type::Health)
    {
        usbv2::Health health;
        if (!usbv2::decodeHealth(control, health))
            emit warning(portName_, QStringLiteral("invalid HEALTH"));
        else if(hasHello_ && control.role==hello_.role && (hello_.availableBusMask&(1U<<control.bus)))
            emit healthReceived(portName_,control.bus,health);
        return;
    }
    if (control.type == usbv2::Type::Error)
    {
        usbv2::ErrorRecord error;
        if (hasHello_ && control.role==hello_.role && (hello_.availableBusMask&(1U<<control.bus)) && usbv2::decodeError(control, error))
            emit errorReceived(portName_, control.bus, error);
        else
            emit warning(portName_, QStringLiteral("invalid ERROR"));
    }
}

bool UsbSerialWorker::admitIncomingControl(
    std::size_t wireSize, const usbv2::Control* control)
{
    if (controlBudgetViolated_) return false;
    const qint64 now = clock_.isValid() ? clock_.elapsed() : 0;
    while (!controlByteTimes_.isEmpty() &&
           now - controlByteTimes_.head().first >= 1000)
    {
        controlBytesInWindow_ -= controlByteTimes_.dequeue().second;
    }
    if (controlBytesInWindow_ + static_cast<int>(wireSize) > 200)
    {
        // HEALTH is telemetry only. Its enqueue-time budget on the ESP and
        // arrival-time budget here can differ at a one-second boundary.
        // Discard just this excess snapshot; never interrupt CAN_RX for it.
        usbv2::Health health;
        if (control != nullptr && control->type == usbv2::Type::Health &&
            hasHello_ && control->role == hello_.role &&
            usbv2::decodeHealth(*control, health))
        {
            ++rxDiscardedHealthBudget_;
            emit healthReceived(portName_,control->bus,health);
            return false;
        }
        // A periodic HELLO for the already-authorized boot/session carries
        // no new information. A different or invalid HELLO must still close
        // the session rather than letting a board swap inherit old authority.
        if (control != nullptr && control->type == usbv2::Type::Hello &&
            hasHello_)
        {
            usbv2::Hello candidate;
            if (usbv2::decodeHello(*control, candidate))
            {
                bool same = candidate.role == hello_.role &&
                    candidate.capabilities == hello_.capabilities &&
                    candidate.bootEpoch == hello_.bootEpoch &&
                    candidate.sessionToken == hello_.sessionToken &&
                    candidate.hardwareId == hello_.hardwareId &&
                    candidate.availableBusMask == hello_.availableBusMask &&
                    candidate.busCount == hello_.busCount;
                for (std::size_t i = 0; same && i < candidate.busCount; ++i)
                    same = candidate.buses[i].bus == hello_.buses[i].bus &&
                        candidate.buses[i].bitrate == hello_.buses[i].bitrate;
                if (same)
                {
                    ++rxDiscardedRepeatHelloBudget_;
                    return false;
                }
            }
        }
        // Source-compliant controls can cross a host window together, even
        // without telemetry: seven TX_RESULTs (196 bytes) plus one delayed
        // reply from the next producer window make 224 arrival bytes.
        // Preserve valid results/lifecycle events on the current role/bus.
        // Do not append burst entries: the accounting queue remains bounded
        // by its existing 200-byte allowance. Session identity is still
        // checked by the manager for HELLO and pending TX results.
        const bool declaredBus = control != nullptr && hasHello_ &&
            control->role == hello_.role &&
            (hello_.availableBusMask & (1u << control->bus)) != 0 &&
            std::any_of(hello_.buses.begin(),
                        hello_.buses.begin() + hello_.busCount,
                        [control](const usbv2::BusDescriptor& bus)
                        { return bus.bus == control->bus; });
        if (declaredBus)
        {
            usbv2::ErrorRecord event;
            if ((control->type == usbv2::Type::Error &&
                 usbv2::decodeError(*control, event)) ||
                (control->type == usbv2::Type::TxResult && [&]{usbv2::TxResult r;return usbv2::decodeTxResult(*control,r);}()))
            {
                ++rxAdmittedControlBursts_;
                return true;
            }
            // The shared credit view in the bounded mailbox filters unknown
            // and duplicate replies. Arrival timing never decides ownership.
        }
        rxDiagnosticTimer_->stop();
        publishRxDiagnostics();
        controlBudgetViolated_ = true;
        hasHello_ = false;
        hello_ = {};
        writeQueue_.clear();
        writeInFlight_.clear();
        writeActive_ = false;
        if (serial_->isOpen()) serial_->close();
        emit warning(portName_, QStringLiteral("device exceeded 200-byte rolling USB control budget"));
        emit closed(portName_);
        return false;
    }
    controlByteTimes_.enqueue({now, static_cast<int>(wireSize)});
    controlBytesInWindow_ += static_cast<int>(wireSize);
    return true;
}

void UsbSerialWorker::writeControl(
    const std::array<std::uint8_t, usbv2::kControlMaxSize>& wire,
    std::size_t size, std::uint32_t correlation)
{
    if (writeQueue_.size() + (writeActive_ ? 1 : 0) >= 64)
    {
        rejectWrite(correlation,QStringLiteral("USB write queue is full"),false);
        return;
    }
    const QByteArray bytes(reinterpret_cast<const char*>(wire.data()),
                           static_cast<qsizetype>(size));
    writeQueue_.enqueue({bytes, correlation});
    flushWrites();
}

void UsbSerialWorker::flushWrites()
{
    if (!writable_()) return;
    if (!writeActive_ && !writeQueue_.isEmpty())
    {
        const PendingWrite next = writeQueue_.dequeue();
        writeInFlight_ = next.bytes;
        writeCorrelation_ = next.correlation;
        writeStartedMs_ = clock_.isValid() ? clock_.elapsed() : 0;
        writeFailures_ = 0;
        writeActive_ = true;
        writeMadeProgress_=false;
    }
    if (!writeActive_) return;
    if (!writeMadeProgress_) {
        const auto now=writeRateClock_.nsecsElapsed();
        constexpr qint64 windowNs=1000000000LL;
        while(!txWriteTimesNs_.isEmpty()&&now-txWriteTimesNs_.head()>=windowNs)
            txWriteTimesNs_.dequeue();
        if(txWriteTimesNs_.size()>=7){
            const auto remaining=windowNs-(now-txWriteTimesNs_.head());
            QTimer::singleShot(int((remaining+999999)/1000000),this,&UsbSerialWorker::flushWrites);
            return;
        }
        // Rate waiting is not a UART stall. Start the serial deadline only
        // when the first write attempt is actually allowed to run.
        if(!writeFailures_)writeStartedMs_=clock_.isValid()?clock_.elapsed():0;
    }
    const qint64 accepted = writer_(writeInFlight_);
    if (accepted <= 0)
    {
        ++writeFailures_;
        if (writeFailures_ >= 3 ||
            (clock_.isValid() && clock_.elapsed() - writeStartedMs_ >= 250))
        {
            failWrites(QStringLiteral("USB TX write stalled or failed"));
            return;
        }
        QTimer::singleShot(10, this, &UsbSerialWorker::flushWrites);
        return;
    }
    // Charge once, after positive acceptance: using the later receipt time is
    // conservative even if the writer itself took time to return. Remainders
    // of this same partial record must continue without another rate slot.
    if(!writeMadeProgress_)txWriteTimesNs_.enqueue(writeRateClock_.nsecsElapsed());
    writeFailures_ = 0;
    writeMadeProgress_=true;
    writeInFlight_.remove(0, static_cast<qsizetype>(accepted));
    if (writeInFlight_.isEmpty())
    {
        writeActive_ = false;
        writeCorrelation_ = 0;
    }
    QTimer::singleShot(0, this, &UsbSerialWorker::flushWrites);
}

void UsbSerialWorker::failWrites(const QString& reason)
{
    if (!streamFaulted_)
    {
        rxDiagnosticTimer_->stop();
        publishRxDiagnostics();
    }
    if (writeActive_) rejectWrite(writeCorrelation_, reason,writeMadeProgress_);
    for (const PendingWrite& pending : std::as_const(writeQueue_))
        rejectWrite(pending.correlation, reason,false);
    writeQueue_.clear();
    writeInFlight_.clear();
    writeActive_ = false;
    writeCorrelation_ = 0;
    writeFailures_ = 0;
    if (serial_->isOpen()) serial_->close();
    hasHello_ = false;
    hello_ = {};
    emit warning(portName_, reason);
    emit closed(portName_);
}

void UsbSerialWorker::rejectWrite(quint32 id,const QString& reason,bool written){
    if(!written)outstanding_.remove(id);
    emit txWriteFailed(id,reason,written);emit txRejected(id,reason);
}
bool UsbSerialWorker::matchingResult(const usbv2::Control& control) const {
    usbv2::TxResult r;
    if(!hasHello_||control.role!=hello_.role||!usbv2::decodeTxResult(control,r))return false;
    const auto it=outstanding_.constFind(r.correlation);
    return it!=outstanding_.cend()&&it->bus==control.bus&&it->raw.id==r.canId
        &&it->bootEpoch==hello_.bootEpoch&&it->sessionToken==hello_.sessionToken;
}
