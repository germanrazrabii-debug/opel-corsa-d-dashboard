#include "usb_device_manager.h"

#include <QDateTime>
#include <QMetaObject>
#include <QSerialPortInfo>
#include <QSet>
#include <QStringList>

#include <array>

namespace {
// 2026-09-23 authoritative dual passive capture: A/COM12 and B/COM18.
// Binding is by HELLO role/eFuse ID, never by transient COM port number.
constexpr std::uint64_t kCanHighHardwareId = 44785001633520ULL;
constexpr std::uint64_t kCanMultiHardwareId = 84461904674736ULL;
}

bool UsbDeviceManager::isCandidateUsbBridge(quint16 vendorId, quint16 productId)
{
    // This narrows serial discovery, but many CP210x bridges share VID/PID.
    // Only the HELLO role and eFuse ID authorize a Corsa board.
    return vendorId == 0x10C4 && productId == 0xEA60;
}

UsbDeviceManager::UsbDeviceManager(QObject* parent) : QObject(parent)
{
    qRegisterMetaType<usbv2::Hello>();
    qRegisterMetaType<usbv2::CanRx>();
    qRegisterMetaType<usbv2::TxRequest>();
    qRegisterMetaType<usbv2::TxResult>();
    qRegisterMetaType<usbv2::ErrorRecord>();
    discoveryTimer_.setInterval(5000);
    // It is a member, not heap-allocated, so detach it explicitly in the
    // destructor. Parenting makes its affinity follow this manager when the
    // manager moves to the network thread.
    discoveryTimer_.setParent(this);
    pendingTimer_.setInterval(100);
    pendingTimer_.setParent(this);
    rxDiagnosticTimer_.setInterval(10000);
    rxDiagnosticTimer_.setParent(this);
    connect(&discoveryTimer_, &QTimer::timeout,
            this, &UsbDeviceManager::discover);
    connect(&pendingTimer_, &QTimer::timeout,
            this, &UsbDeviceManager::expirePendingTx);
    connect(&rxDiagnosticTimer_, &QTimer::timeout,
            this, &UsbDeviceManager::publishRxDiagnostics);
    txClock_.start();
}

UsbDeviceManager::~UsbDeviceManager()
{
    discoveryTimer_.setParent(nullptr);
    pendingTimer_.setParent(nullptr);
    rxDiagnosticTimer_.setParent(nullptr);
    removeDevices();
}

void UsbDeviceManager::start()
{
    discover();
    discoveryTimer_.start();
    pendingTimer_.start();
    rxDiagnosticTimer_.start();
}

void UsbDeviceManager::discover()
{
    QSet<QString> present;
    QStringList inventory;
    for (const QSerialPortInfo& info : QSerialPortInfo::availablePorts())
    {
        inventory.append(QStringLiteral("%1 VID=%2 PID=%3")
            .arg(info.portName())
            .arg(info.hasVendorIdentifier()
                     ? QString::number(info.vendorIdentifier(), 16)
                     : QStringLiteral("missing"))
            .arg(info.hasProductIdentifier()
                     ? QString::number(info.productIdentifier(), 16)
                     : QStringLiteral("missing")));
        if (!info.hasVendorIdentifier() || !info.hasProductIdentifier() ||
            !isCandidateUsbBridge(info.vendorIdentifier(),
                                  info.productIdentifier()))
            continue;
        present.insert(info.portName());
        if (!devices_.contains(info.portName()))
            emit diagnostic(QStringLiteral("USB discovery candidate %1 VID=%2 PID=%3")
                .arg(info.portName())
                .arg(info.vendorIdentifier(), 4, 16, QLatin1Char('0'))
                .arg(info.productIdentifier(), 4, 16, QLatin1Char('0')));
        addPort(info.portName());
    }
    inventory.sort();
    const QString inventoryText = inventory.join(QStringLiteral("; "));
    if (!discoverySnapshotLogged_ || inventoryText != lastDiscoveryInventory_)
    {
        emit diagnostic(QStringLiteral("USB serial inventory: %1")
                        .arg(inventoryText.isEmpty()
                                 ? QStringLiteral("none") : inventoryText));
        lastDiscoveryInventory_ = inventoryText;
    }
    if (!discoverySnapshotLogged_ || present != lastCandidatePorts_)
    {
        QStringList names = present.values();
        names.sort();
        emit diagnostic(QStringLiteral("USB discovery candidate_count=%1 ports=%2")
            .arg(present.size()).arg(names.join(',')));
        lastCandidatePorts_ = present;
    }
    discoverySnapshotLogged_ = true;
    const auto known = devices_.keys();
    for (const QString& port : known)
        if (!present.contains(port)) removePort(port);
    for (Device* device : devices_)
        QMetaObject::invokeMethod(device->worker, "start", Qt::QueuedConnection);
}

void UsbDeviceManager::removePort(const QString& portName)
{
    Device* device = devices_.take(portName);
    if (!device) return;
    emit diagnostic(QStringLiteral("USB %1 discovery port disappeared").arg(portName));
    // Put it back while invalidating so the state-reset helper can clear the
    // session and reject its unresolved correlations exactly once.
    devices_.insert(portName, device);
    invalidatePortSession(portName, QStringLiteral("USB port disappeared"));
    devices_.remove(portName);
    if (device->thread->isRunning())
    {
        QMetaObject::invokeMethod(device->worker, "stop",
                                  Qt::BlockingQueuedConnection);
        device->thread->quit();
        device->thread->wait();
    }
    delete device->worker;
    delete device->thread;
    delete device;
}

void UsbDeviceManager::stop()
{
    discoveryTimer_.stop();
    pendingTimer_.stop();
    rxDiagnosticTimer_.stop();
    for(const auto& port:devices_.keys())invalidatePortSession(port,"host_stopping");
    removeDevices();
}

void UsbDeviceManager::addPort(const QString& portName)
{
    if (devices_.contains(portName)) return;
    auto* device = new Device;
    device->thread = new QThread;
    device->thread->setObjectName(QStringLiteral("USB %1").arg(portName));
    device->worker = new UsbSerialWorker(portName);
    device->worker->moveToThread(device->thread);
    connect(device->thread, &QThread::started,
            device->worker, &UsbSerialWorker::start);
    attachRx(device,portName);
    connect(device->worker, &UsbSerialWorker::opened,
            this, [this](const QString& port)
    { emit diagnostic(QStringLiteral("USB %1 opened at 1000000 8N1").arg(port)); });
    connect(device->worker, &UsbSerialWorker::diagnostic,
            this, [this](const QString& port, const QString& message)
    { emit diagnostic(QStringLiteral("USB %1 %2").arg(port, message)); });


    connect(device->worker, &UsbSerialWorker::warning,
            this, [this](const QString& port, const QString& message)
    { emit warning(QStringLiteral("USB %1: %2").arg(port, message)); });
    devices_.insert(portName, device);
    device->thread->start();
}

UsbDeviceManager::Device* UsbDeviceManager::deviceForBus(std::uint8_t bus)
{
    for (Device* device : devices_)
    {
        if (!device->hasHello) continue;
        if ((device->hello.availableBusMask & (1u << bus)) == 0) continue;
        if (bus == 0 && device->hello.role != usbv2::Role::CanHigh) continue;
        if ((bus == 1 || bus == 2) &&
            device->hello.role != usbv2::Role::CanMulti) continue;
        return device;
    }
    return nullptr;
}

void UsbDeviceManager::onHello(const QString& port, const usbv2::Hello& hello)
{
    Device* device = devices_.value(port, nullptr);
    if (!device) return;
    const bool identityAllowed = hello.role == usbv2::Role::CanHigh
        ? hello.hardwareId == kCanHighHardwareId
        : (hello.role == usbv2::Role::CanMulti &&
           hello.hardwareId == kCanMultiHardwareId);
    if (!identityAllowed)
    {
        invalidatePortSession(port, QStringLiteral("USB HELLO hardware identity rejected"));
        emit warning(QStringLiteral("USB %1 HELLO rejected role=%2 hardware_id=%3")
                     .arg(port).arg(static_cast<int>(hello.role))
                     .arg(hello.hardwareId));
        return;
    }
    if (device->hasHello && sameHello(device->hello, hello))
        return;
    for (auto it = devices_.cbegin(); it != devices_.cend(); ++it)
    {
        if (it.key() == port || !it.value()->hasHello) continue;
        if (it.value()->hello.role == hello.role ||
            it.value()->hello.hardwareId == hello.hardwareId)
        {
            invalidatePortSession(port, QStringLiteral("USB duplicate HELLO identity rejected"));
            emit warning(QStringLiteral("USB %1 HELLO rejected duplicate role=%2 hardware_id=%3")
                         .arg(port).arg(static_cast<int>(hello.role))
                         .arg(hello.hardwareId));
            return;
        }
    }
    invalidatePortSession(port, QStringLiteral("USB HELLO session replaced"));
    device->hello = hello;
    device->hasHello = true;
    ++device->sessionGeneration;
    device->clocks.fill(0);
    const auto pendingIds=pendingTx_.keys();
    for(auto id:pendingIds){auto it=pendingTx_.find(id);if(it->hardwareId!=hello.hardwareId)continue;
        if(it->bootEpoch!=hello.bootEpoch||it->sessionToken!=hello.sessionToken){completeLocal(id,AppTx::Outcome::Unknown,"new_device_boot_or_session");continue;}
        it->port=port;it->sessionGeneration=device->sessionGeneration;pendingPorts_[id]=port;
    }
    emit diagnostic(QStringLiteral("USB %1 HELLO accepted role=%2 hardware_id=%3 "
                                   "epoch=%4 bus_mask=%5 generation=%6")
        .arg(port).arg(static_cast<int>(hello.role)).arg(hello.hardwareId)
        .arg(hello.bootEpoch).arg(hello.availableBusMask)
        .arg(device->sessionGeneration));
    publishTxCapabilities();
    emit sessionAuthorized(hello.availableBusMask);
    emit sessionChanged();
}

void UsbDeviceManager::onFrame(const QString& port, const usbv2::CanRx& frame)
{
    // Offline legacy test seam. Production RX exclusively enters attachRx's
    // direct callback, which stamps receipt before any queued manager delivery.
    onFrameReceived(port,frame,std::chrono::steady_clock::now(),0);
}

void UsbDeviceManager::onFrameReceived(const QString& port,const usbv2::CanRx& frame,
    std::chrono::steady_clock::time_point received_at,std::uint64_t capture_us)
{
    Device* device = devices_.value(port, nullptr);
    if (!device) return;
    if(frame.bus>=3){++device->rxDroppedBus;return;}
    if (!device->hasHello) { ++device->rxDroppedNoSession; return; }
    if (device->hello.role != frame.role) { ++device->rxDroppedRole; return; }
    bool advertised = (device->hello.availableBusMask & (1u << frame.bus)) != 0;
    for (std::size_t i = 0; i < device->hello.busCount; ++i)
        advertised = advertised &&
            std::any_of(device->hello.buses.begin(),
                        device->hello.buses.begin() + device->hello.busCount,
                        [&frame](const usbv2::BusDescriptor& descriptor)
                        { return descriptor.bus == frame.bus; });
    if (!advertised) { ++device->rxDroppedBus; return; }
    ++device->rxAccepted[frame.bus];
    T_RAW_CAN_Frame converted;
    converted.bus = frame.bus;
    converted.flags = frame.raw.flags;
    converted.dlc = frame.raw.dlc;
    converted.can_id = frame.raw.id;
    converted.sequence = frame.sequence;
    converted.data = frame.raw.data;
    converted.received_at=received_at;
    auto& clocks = device->clocks;
    if(capture_us)clocks[frame.bus]=capture_us;
    else if (clocks[frame.bus] == 0)
        clocks[frame.bus] = static_cast<std::uint64_t>(
            QDateTime::currentMSecsSinceEpoch()) * 1000ULL;
    else
        clocks[frame.bus] += frame.deltaTimeMs * 1000ULL;
    converted.timestamp_us = clocks[frame.bus];
    emit frameReceived(converted);
}

void UsbDeviceManager::attachRx(Device* device,const QString& port)
{
    const auto rx=device->rx;
    rx->tx_credits=txCredits_;
    connect(device->worker,&UsbSerialWorker::txResultReceived,this,
        [this,port,rx](const QString&,const usbv2::TxResult& value){UsbRxMailbox::Record r;r.kind=UsbRxMailbox::Kind::TxResult;r.tx_result=value;r.received_at=std::chrono::steady_clock::now();r.received_pc_ms=QDateTime::currentMSecsSinceEpoch();queueRx(port,rx,r);},Qt::DirectConnection);
    connect(device->worker,&UsbSerialWorker::txWriteFailed,this,
        [this,port,rx](quint32 id,const QString& why,bool written){UsbRxMailbox::Record r;r.kind=UsbRxMailbox::Kind::WriteFailure;r.correlation=id;r.reason=why;r.may_have_written=written;r.received_at=std::chrono::steady_clock::now();r.received_pc_ms=QDateTime::currentMSecsSinceEpoch();queueRx(port,rx,r);},Qt::DirectConnection);
    connect(device->worker,&UsbSerialWorker::healthReceived,this,
        [this,port,rx](const QString&,quint8 bus,const usbv2::Health& value){UsbRxMailbox::Record r;r.kind=UsbRxMailbox::Kind::Health;r.bus=bus;r.health=value;r.received_at=std::chrono::steady_clock::now();queueRx(port,rx,r);},Qt::DirectConnection);
    connect(device->worker,&UsbSerialWorker::errorReceived,this,
        [this,port,rx](const QString&,quint8 bus,const usbv2::ErrorRecord& value){UsbRxMailbox::Record r;r.kind=UsbRxMailbox::Kind::Error;r.bus=bus;r.error=value;queueRx(port,rx,r);},Qt::DirectConnection);
    // Direct callbacks touch only the mutex-protected mailbox. No manager or
    // presentation state is accessed from the serial worker thread.
    connect(device->worker,&UsbSerialWorker::frameReceived,this,
        [this,port,rx](const QString&,const usbv2::CanRx& frame){
            UsbRxMailbox::Record r;r.frame=frame;r.received_at=std::chrono::steady_clock::now();queueRx(port,rx,r);
        },Qt::DirectConnection);
    connect(device->worker,&UsbSerialWorker::helloReceived,this,
        [this,port,rx](const QString&,const usbv2::Hello& hello){
            UsbRxMailbox::Record r;r.kind=UsbRxMailbox::Kind::Hello;r.hello=hello;queueRx(port,rx,r);
        },Qt::DirectConnection);
    connect(device->worker,&UsbSerialWorker::closed,this,
        [this,port,rx](const QString&){
            UsbRxMailbox::Record r;r.kind=UsbRxMailbox::Kind::Closed;queueRx(port,rx,r);
        },Qt::DirectConnection);
}

void UsbDeviceManager::queueRx(const QString& port,const std::shared_ptr<UsbRxMailbox>& rx,UsbRxMailbox::Record record)
{
    if(rx->push(record))QMetaObject::invokeMethod(this,[this,port,rx]{drainRx(port,rx);},Qt::QueuedConnection);
}

void UsbDeviceManager::drainRx(const QString& port,const std::shared_ptr<UsbRxMailbox>& rx)
{
    auto* device=devices_.value(port,nullptr);
    if(!device || device->rx!=rx)return; // A removed port cannot feed its replacement.
    const auto batch=rx->take();
    for(const auto& r:batch) {
        if(r.kind==UsbRxMailbox::Kind::Hello)onHello(port,r.hello);
        else if(r.kind==UsbRxMailbox::Kind::Closed)invalidatePortSession(port,QStringLiteral("USB RX closed/reset"));
        else if(r.kind==UsbRxMailbox::Kind::Frame)onFrameReceived(port,r.frame,r.received_at,r.capture_us);
        else if(r.kind==UsbRxMailbox::Kind::TxResult)onTxResult(port,r.tx_result,r.received_pc_ms,r.received_at);
        else if(r.kind==UsbRxMailbox::Kind::WriteFailure) {
            auto it=pendingTx_.find(r.correlation);
            // A positive partial UART write cannot prove that the device did
            // not consume the request. Keep the same physical owner as the
            // worker/broker until matching late evidence or a new boot.
            if(it!=pendingTx_.end()&&it->port==port)completeLocal(r.correlation,r.may_have_written?AppTx::Outcome::Unknown:AppTx::Outcome::NotSent,r.reason,!r.may_have_written,r.received_pc_ms,r.received_at);
        } else if(r.kind==UsbRxMailbox::Kind::Health&&device->hasHello){
            device->health.insert(r.bus,r.health);device->health_at.insert(r.bus,r.received_at);device->shared_health=r.health;
            const auto age=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-r.received_at).count();
            emit healthStatusChanged(r.bus,r.health.stateFlags,qMax<qint64>(0,age));
        }
        else if(r.kind==UsbRxMailbox::Kind::Error&&device->hasHello) {
            if(r.error.event>=1&&r.error.event<=6){T_CAN_BUS_Lifecycle life;life.bus=r.bus;
                life.event=static_cast<CorsaCanProtocol::BusLifecycleEvent>(r.error.event);life.state_flags=r.error.state;
                life.sequence=r.error.sequence;life.reason=r.error.reason;life.timestamp_us=r.error.timestampUs;
                emit lifecycleReceived(life,0,QDateTime::currentMSecsSinceEpoch());
            } else emit diagnostic(QStringLiteral("USB %1 diagnostic event=%2 device_diag_id=%3 reason=%4").arg(port).arg(r.error.event).arg(r.error.sequence).arg(r.error.reason));
        }
    }
    if(rx->completeDrain())QMetaObject::invokeMethod(this,[this,port,rx]{drainRx(port,rx);},Qt::QueuedConnection);
}

void UsbDeviceManager::onTxResult(const QString& port,const usbv2::TxResult& wire,qint64 receivedMs,
    std::chrono::steady_clock::time_point receivedAt)
{
    auto it=pendingTx_.find(wire.correlation);if(it==pendingTx_.end())return;
    const auto* device=devices_.value(port,nullptr);
    if(!device||!device->hasHello||it->port!=port||it->hardwareId!=device->hello.hardwareId
        ||it->bootEpoch!=device->hello.bootEpoch||it->sessionToken!=device->hello.sessionToken
        ||it->sessionGeneration!=device->sessionGeneration||it->canId!=wire.canId
        ||wire.role!=device->hello.role||wire.bus!=it->bus)return;
    T_CAN_TX_Result result;result.bus=it->bus;result.request_id=wire.correlation;result.can_id=wire.canId;
    result.tx_buffer=wire.txBuffer;result.timestamp_us=wire.timestampUs;
    result.host_received_ms=receivedMs?receivedMs:QDateTime::currentMSecsSinceEpoch();result.host_received_at=receivedAt;
    result.app_outcome_valid=true;result.raw_usb_code=wire.resultCode;
    result.outcome=AppTx::usbOutcome(wire.resultCode);result.reason=AppTx::usbReason(wire.resultCode);
    if(wire.resultCode==0 && (wire.bus==2?wire.txBuffer!=0xFF:wire.txBuffer>2)){
        result.outcome=AppTx::Outcome::Unknown;result.reason="invalid_sent_buffer";
    }
    result.status=result.outcome==AppTx::Outcome::Sent?CorsaCanProtocol::TxStatus::SENT:CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
    pendingTx_.erase(it);pendingPorts_.remove(wire.correlation);pendingBuses_.remove(wire.correlation);
    txCredits_->remove(wire.correlation);
    emit txResultReceived(result,result.host_received_ms);
    emit txCreditReleased(wire.correlation);
}
void UsbDeviceManager::completeLocal(quint32 id,AppTx::Outcome outcome,const QString& reason,bool release,
    qint64 receivedMs,std::chrono::steady_clock::time_point receivedAt)
{
    auto it=pendingTx_.find(id);
    T_CAN_TX_Result result;result.request_id=id;result.app_outcome_valid=true;result.outcome=outcome;result.reason=reason;
    result.host_received_ms=receivedMs?receivedMs:QDateTime::currentMSecsSinceEpoch();result.host_received_at=receivedAt;
    result.wire_credit_held=!release;
    if(it!=pendingTx_.end()){
        result.bus=it->bus;result.can_id=it->canId;
        const bool already=it->timedOut;
        if(release){pendingTx_.erase(it);pendingPorts_.remove(id);pendingBuses_.remove(id);txCredits_->remove(id);}
        else it->timedOut=true;
        if(already){if(release)emit txCreditReleased(id);return;}
    }
    emit txResultReceived(result,result.host_received_ms);
    if(release)emit txCreditReleased(id);
    emit txRejected(id,reason); // Legacy observers only; production broker consumes structured results.
}
void UsbDeviceManager::sendTx(const T_CAN_TX_Request& request)
{
    auto reject=[&](const QString& reason){T_CAN_TX_Result r;r.request_id=request.request_id;r.bus=request.bus;
        r.can_id=request.can_id;r.app_outcome_valid=true;r.outcome=AppTx::Outcome::NotSent;r.reason=reason;
        emit txResultReceived(r,QDateTime::currentMSecsSinceEpoch());emit txRejected(request.request_id,reason);};
    if(!AppTx::busValid(request.bus)||!CorsaCanProtocol::flags_valid(request.flags)
        ||!CorsaCanProtocol::dlc_valid(request.dlc)||!CorsaCanProtocol::can_id_valid(request.can_id,request.flags)){reject("invalid_frame");return;}
    if(pendingTx_.contains(request.request_id)){emit diagnostic("duplicate unresolved request ID ignored");return;}
    auto* device=deviceForBus(request.bus);
    if(!device){reject("device_not_connected");return;}
    usbv2::TxRequest tx;tx.correlation=request.request_id;tx.bootEpoch=device->hello.bootEpoch;tx.sessionToken=device->hello.sessionToken;
    tx.bus=request.bus;tx.raw.id=request.can_id;tx.raw.flags=request.flags;tx.raw.dlc=request.dlc;tx.raw.data=request.data;
    if(!usbv2::txAuthorized(tx,device->hello)){reject("unsupported_bus_or_missing_capability");return;}
    QString reason;if(!admitTx(request,reason)){reject(reason);return;}
    pendingPorts_.insert(request.request_id,device->worker->portName());pendingBuses_.insert(request.request_id,request.bus);
    pendingTx_.insert(request.request_id,{device->worker->portName(),request.bus,request.can_id,device->hello.hardwareId,
        device->hello.bootEpoch,device->hello.sessionToken,device->sessionGeneration,txClock_.elapsed()});
    txCredits_->insert(request.request_id,{device->hello.hardwareId,device->hello.bootEpoch,device->hello.sessionToken,request.bus,request.can_id});
    QMetaObject::invokeMethod(device->worker,"sendTx",Qt::QueuedConnection,Q_ARG(usbv2::TxRequest,tx));
}
void UsbDeviceManager::publishTxCapabilities()
{
    quint8 mask=0;
    for(const auto* d:devices_)if(d->hasHello&&(d->hello.capabilities&usbv2::kCapTxFlowControl))
        for(int bus=0;bus<3;++bus)if((d->hello.availableBusMask&(1U<<bus))&&(d->hello.capabilities&(usbv2::kCapTxBus0<<bus)))mask|=1U<<bus;
    emit txCapabilitiesChanged(mask);
}

bool UsbDeviceManager::sameHello(
    const usbv2::Hello& left, const usbv2::Hello& right) const
{
    if (left.role != right.role || left.capabilities != right.capabilities ||
        left.bootEpoch != right.bootEpoch ||
        left.sessionToken != right.sessionToken ||
        left.hardwareId != right.hardwareId ||
        left.availableBusMask != right.availableBusMask ||
        left.busCount != right.busCount) return false;
    for (std::size_t i = 0; i < left.busCount; ++i)
        if (left.buses[i].bus != right.buses[i].bus ||
            left.buses[i].bitrate != right.buses[i].bitrate) return false;
    return true;
}

int UsbDeviceManager::txAdmissionDelayMs(quint8 bus)
{
    if(!AppTx::busValid(bus))return -1;
    const auto* device=deviceForBus(bus);
    if(!device || !(device->hello.capabilities&usbv2::kCapTxFlowControl)
        || !(device->hello.capabilities&(usbv2::kCapTxBus0<<bus)))return -1;
    int count=0;
    for(const auto& pending:pendingTx_)
        if(AppTx::deviceIndex(pending.bus)==AppTx::deviceIndex(bus))++count;
    if(count>=64)return 10;
    auto& times=deviceTxTimes_[AppTx::deviceIndex(bus)];
    const auto now=txClock_.elapsed();
    while(!times.isEmpty()&&now-times.head()>=1000)times.dequeue();
    return times.size()<7?0:int(1000-(now-times.head()));
}

bool UsbDeviceManager::admitTx(const T_CAN_TX_Request& request,QString& reason)
{
    if(!request.request_id){reason="USB TX correlation must be nonzero";return false;}
    if(pendingTx_.contains(request.request_id)){reason="USB TX correlation is already unresolved";return false;}
    int count=0;for(const auto& p:pendingTx_)if(AppTx::deviceIndex(p.bus)==AppTx::deviceIndex(request.bus))++count;
    if(count>=64){reason="USB TX response-credit window is full";return false;}
    auto& times=deviceTxTimes_[AppTx::deviceIndex(request.bus)];const auto now=txClock_.elapsed();
    while(!times.isEmpty()&&now-times.head()>=1000)times.dequeue();
    if(times.size()>=7){reason="USB TX device rate exceeds 7 per second";return false;}
    times.enqueue(now);return true;
}
void UsbDeviceManager::expirePendingTx()
{
    const auto now=txClock_.elapsed();const auto ids=pendingTx_.keys();
    for(auto id:ids)if(!pendingTx_.value(id).timedOut && now-pendingTx_.value(id).createdAtMs>=30000)
        completeLocal(id,AppTx::Outcome::Unknown,"USB TX_RESULT timeout",false);
    // Timed-out requests still consume the device's unresolved credit until a
    // matching wire result or session loss. Never replay them automatically.
}

void UsbDeviceManager::publishRxDiagnostics()
{
    for (auto it = devices_.begin(); it != devices_.end(); ++it)
    {
        Device* device = it.value();
        const auto rx=device->rx->stats();
        if(!device->health.isEmpty()){
            const auto& shared=device->shared_health;
            emit diagnostic(QStringLiteral("USB %1 board TX accepted=%2 rejected=%3 results_uart=%4 (shared across buses)")
                .arg(it.key()).arg(shared.counters[5]).arg(shared.counters[6]).arg(shared.counters[7]));
            for(auto h=device->health.cbegin();h!=device->health.cend();++h)
                emit diagnostic(QStringLiteral("USB %1 health bus=%2 flags=%3 overflow_or_sw_missed=%4")
                    .arg(it.key()).arg(h.key()).arg(h->stateFlags).arg(h->counters[0]));
        }
        emit diagnostic(QStringLiteral("USB %1 mailbox total_rx=%2 dropped_frames=%3 dropped_controls=%4 depth=%5 high_water=%6 wakeups=%7")
            .arg(it.key()).arg(rx.frames).arg(rx.dropped_frames).arg(rx.dropped_controls)
            .arg(rx.size).arg(rx.high_water).arg(rx.wakeups));
        emit diagnostic(QStringLiteral("USB %1 manager A6/10s bound=%2 "
                                       "accepted bus0=%3 bus1=%4 bus2=%5 "
                                       "dropped_no_session=%6 dropped_role=%7 dropped_bus=%8")
            .arg(it.key()).arg(device->hasHello ? 1 : 0)
            .arg(device->rxAccepted[0]).arg(device->rxAccepted[1])
            .arg(device->rxAccepted[2]).arg(device->rxDroppedNoSession)
            .arg(device->rxDroppedRole).arg(device->rxDroppedBus));
        device->rxAccepted.fill(0);
        device->rxDroppedNoSession = device->rxDroppedRole = device->rxDroppedBus = 0;
    }
}

void UsbDeviceManager::removeDevices()
{
    const auto devices = devices_.values();
    devices_.clear();
    // Retain bounded UNKNOWN tombstones across stop/start of the host link.
    // Only a physical result or a proven new firmware boot/session frees them.
    for (Device* device : devices)
    {
        if (device->thread->isRunning())
        {
            QMetaObject::invokeMethod(device->worker, "stop",
                                      Qt::BlockingQueuedConnection);
            device->thread->quit();
            device->thread->wait();
        }
        delete device->worker;
        delete device->thread;
        delete device;
    }
}

void UsbDeviceManager::invalidatePortSession(
    const QString& port, const QString& reason)
{
    Device* device = devices_.value(port, nullptr);
    if (device)
    {
        const quint8 invalidatedBuses = device->hasHello ? device->hello.availableBusMask : 0;
        device->hasHello = false;
        device->hello = {};
        device->clocks.fill(0);device->health.clear();device->health_at.clear();
        ++device->sessionGeneration;
        if (invalidatedBuses != 0) emit sessionInvalidated(invalidatedBuses);
    }
    publishTxCapabilities();
    const auto ids = pendingPorts_.keys(port);
    for (quint32 id : ids)
    {
        completeLocal(id,AppTx::Outcome::Unknown,reason,false);
    }
}
