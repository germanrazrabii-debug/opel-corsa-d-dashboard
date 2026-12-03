// Offline audit of 432509d. No discover/start/open calls on USB objects.
// Private access is a test-only observation seam; production files stay unchanged.
#include <QtCore>
#include <QtNetwork>
#include <QtSql>
#include <QSerialPort>
#include <QWebSocket>
#include <array>
#include <vector>
#include <mutex>
#include <algorithm>
#include <iostream>
#include <random>
#define private public
#include "usb/usb_device_manager.h"
#include "can/can_stream_service.h"
#include "storage/can_frame_logger.h"
#include "diagnostics/can_tx_broker.h"
#include "diagnostics/elm327_server.h"
#include "audio/audio_service_client.h"
#undef private

static int failures = 0, checks = 0;
static void check(bool ok, const char* name) {
    ++checks; if (!ok) ++failures;
    std::cout << (ok ? "PASS " : "FAIL ") << name << std::endl;
}
static void spin(int ms) {
    QElapsedTimer t; t.start();
    while (t.elapsed() < ms) { QCoreApplication::processEvents(); QThread::msleep(1); }
}
static usbv2::Hello hello(usbv2::Role role) {
    // Captured from role_remap_20260921_writer_fix_preflight.json.
    usbv2::Hello h; h.role=role;
    h.hardwareId=role==usbv2::Role::CanHigh?44785001633520ULL:84461904674736ULL;
    h.bootEpoch=10; h.sessionToken=20; h.capabilities=0xFFFFFFFF;
    if (role==usbv2::Role::CanHigh) { h.availableBusMask=1; h.busCount=1; h.buses[0]={0,500000}; }
    else { h.availableBusMask=6; h.busCount=2; h.buses[0]={1,95238}; h.buses[1]={2,33333}; }
    return h;
}
static UsbDeviceManager::Device* fake(UsbDeviceManager& m, const QString& port) {
    auto* d=new UsbDeviceManager::Device;
    d->thread=new QThread;
    d->worker=new UsbSerialWorker(port); // constructor never opens port
    m.devices_.insert(port,d);
    return d;
}
static usbv2::CanRx frame(int bus=0, int seq=1) {
    usbv2::CanRx f; f.bus=bus; f.role=bus?usbv2::Role::CanMulti:usbv2::Role::CanHigh;
    f.sequence=seq; f.deltaTimeMs=1; f.raw.id=0x123; f.raw.dlc=8;
    f.raw.data={1,2,3,4,5,6,7,8}; return f;
}
static void codecTests() {
    const std::uint8_t text[]={'1','2','3','4','5','6','7','8','9'};
    check(usbv2::crc32(text,9)==0xCBF43926,"CRC32 ISO-HDLC independent vector");
    auto f=frame(); std::array<std::uint8_t,24> wire{}; usbv2::encodeCanRx(f,wire);
    bool all=true;
    for (int offset=0;offset<24;++offset) {
        auto bad=wire; bad[offset]^=1;
        usbv2::CanRxParser p(f.role); usbv2::CanRx out; int count=0;
        for(auto b:bad) count+=p.feed(b,0,out);
        for(auto b:wire) count+=p.feed(b,1,out);
        all &= count==1 && out.raw.data==f.raw.data;
    }
    check(all,"single-byte corruption at all 24 offsets rejects and resyncs");
    all=true;
    for(int offset=0;offset<24;++offset) for(int insertion=0;insertion<2;++insertion) {
        std::vector<std::uint8_t> bad(wire.begin(),wire.end());
        if(insertion) bad.insert(bad.begin()+offset,0x55); else bad.erase(bad.begin()+offset);
        bad.insert(bad.end(),wire.begin(),wire.end());
        usbv2::CanRxParser p(f.role); usbv2::CanRx out; int count=0;
        for(auto b:bad) count+=p.feed(b,0,out);
        all &= count==1;
    }
    check(all,"lost/inserted byte at all positions preserves next CAN frame");
    usbv2::CanRxParser p(f.role); usbv2::CanRx out;
    for(int i=0;i<5;++i)p.feed(wire[i],0xFFFFFFF0u,out);
    check(p.expire(300) && p.timeoutErrors()==1,"partial CAN timeout across uint32 clock rollover");
    auto h=hello(usbv2::Role::CanHigh); h.capabilities=0;
    usbv2::TxRequest tx; tx.bus=0; tx.correlation=1; tx.bootEpoch=h.bootEpoch;
    tx.sessionToken=h.sessionToken; tx.raw.id=0x7DF;
    std::array<std::uint8_t,usbv2::kControlMaxSize> cw{}; std::size_t n=0;
    check(!usbv2::encodeTxRequest(tx,h,cw,n),"TX without capability must be rejected");
    tx.bus=2; check(!usbv2::encodeTxRequest(tx,h,cw,n),"bus2 TX rejected before encoding");
    tx.bus=0;tx.correlation=0;check(!usbv2::encodeTxRequest(tx,h,cw,n),"zero correlation rejected");
    tx.correlation=1;tx.sessionToken++;check(!usbv2::encodeTxRequest(tx,h,cw,n),"stale token rejected by codec");
    h=hello(usbv2::Role::CanHigh);h.buses[0].bitrate=1;h.hardwareId=0;
    usbv2::encodeHello(h,cw,n);usbv2::Control c;usbv2::Hello decoded;
    usbv2::decodeControl(cw.data(),n,c);
    check(!usbv2::decodeHello(c,decoded),"HELLO wrong bitrate/zero hardware rejected");
    // Match the production worker's two independent parsers exactly.
    usbv2::Control health;health.type=usbv2::Type::Health;health.role=f.role;
    health.payloadLength=84;health.payload[0]=2;
    std::copy(wire.begin(),wire.end(),health.payload.begin()+4);
    const bool healthEncoded=usbv2::encodeControl(health,cw,n);
    UsbSerialWorker healthWorker("AUDIT_HEALTH");healthWorker.clock_.start();
    healthWorker.hasHello_=true;healthWorker.hello_=hello(usbv2::Role::CanHigh);
    int phantomFrames=0;
    QObject::connect(&healthWorker,&UsbSerialWorker::frameReceived,[&](auto,auto){++phantomFrames;});
    for(std::size_t i=0;i<n;++i)healthWorker.ingestByte(cw[i],0);
    check(healthEncoded && n==92 && phantomFrames==0,
          "firmware format-2 HEALTH cannot emit nested phantom CAN_RX");
    check(healthWorker.controlBytesInWindow_==92 && !healthWorker.controlBudgetViolated_,
          "92-byte HEALTH contributes to rolling 200-byte USB budget");
    for(auto byte:wire)healthWorker.ingestByte(byte,1);
    check(phantomFrames==1 && healthWorker.receiveBuffer_.isEmpty(),
          "CAN_RX immediately after HEALTH is delivered exactly once");
    h=hello(usbv2::Role::CanHigh);usbv2::encodeHello(h,cw,n);
    usbv2::ControlParser recovery;int got=0;
    for(auto b:std::array<std::uint8_t,4>{0xA7,0xFF,96,0})got+=recovery.feed(b,0,c);
    for(std::size_t i=0;i<n;++i)got+=recovery.feed(cw[i],1,c);
    recovery.expire(300);
    check(got==1,"invalid packed control header must not swallow following HELLO");
}
static void streamTests() {
    BOUNDED_Ring<T_STORED_CAN_Frame> ring(32);CAN_Stream_Service s(&ring);
    int emitted=0,epochs=0;
    QObject::connect(&s,&CAN_Stream_Service::frame_received,[&](auto){++emitted;});
    QObject::connect(&s,&CAN_Stream_Service::epoch_started,[&](auto){++epochs;});
    T_RAW_CAN_Frame f;f.can_id=0x123;f.sequence=65535;f.timestamp_us=1;
    s.accept_usb_frame(f);f.sequence=0;f.timestamp_us++;s.accept_usb_frame(f);
    check(epochs==1,"u16 rollover must preserve stream epoch");
    int before=emitted;s.accept_usb_frame(f);
    check(emitted==before,"duplicate RX must not reach fan-out/storage");
    f.sequence=0x8000;before=emitted;s.accept_usb_frame(f);
    check(emitted==before,"half-range ambiguous RX must not become normal frame");
    f.sequence=0x7FFF;before=emitted;s.accept_usb_frame(f);
    check(emitted==before,"reordered RX must not become normal frame");
}
static void managerTests(QCoreApplication& app) {
    UsbDeviceManager m; auto* a=fake(m,"AUDIT_A");auto* b=fake(m,"AUDIT_B");
    check(m.isCandidateUsbBridge(0x10C4,0xEA60) &&
          !m.isCandidateUsbBridge(0x1A86,0x7523) &&
          !m.isCandidateUsbBridge(0,0),
          "discovery considers only the observed CP210x VID/PID, never generic COM ports");
    UsbDeviceManager diagnosticManager;
    fake(diagnosticManager,"AUDIT_DIAGNOSTIC_A");
    QStringList managerEvents;
    QObject::connect(&diagnosticManager,&UsbDeviceManager::diagnostic,
                     [&](const QString& event){managerEvents << event;});
    diagnosticManager.onHello("AUDIT_DIAGNOSTIC_A",hello(usbv2::Role::CanHigh));
    diagnosticManager.onFrame("AUDIT_DIAGNOSTIC_A",frame());
    diagnosticManager.onFrame("AUDIT_DIAGNOSTIC_A",frame(1));
    diagnosticManager.publishRxDiagnostics();
    check(std::any_of(managerEvents.cbegin(),managerEvents.cend(),
          [](const QString& event){return event.contains("HELLO accepted role=1") &&
                                           event.contains("44785001633520");}) &&
          std::any_of(managerEvents.cbegin(),managerEvents.cend(),
          [](const QString& event){return event.contains("accepted bus0=1") &&
                                           event.contains("dropped_role=1");}),
          "bounded manager diagnostics distinguish authorized A and route drops");
    diagnosticManager.removeDevices();
    UsbDeviceManager roaming;
    auto* roamingA=fake(roaming,"COM47");
    auto* roamingB=fake(roaming,"COM103");
    roaming.onHello("COM47",hello(usbv2::Role::CanHigh));
    roaming.onHello("COM103",hello(usbv2::Role::CanMulti));
    check(roaming.deviceForBus(0)==roamingA &&
          roaming.deviceForBus(1)==roamingB &&
          roaming.deviceForBus(2)==roamingB,
          "roles and eFuse IDs bind on previously unknown COM numbers");
    roaming.removeDevices();
    auto ha=hello(usbv2::Role::CanHigh),hb=hello(usbv2::Role::CanMulti);
    int sessions=0;QObject::connect(&m,&UsbDeviceManager::sessionChanged,[&]{++sessions;});
    m.onHello("AUDIT_A",ha);m.onHello("AUDIT_B",hb);
    check(m.deviceForBus(0)==a && m.deviceForBus(1)==b && m.deviceForBus(2)==b,"A/B bus routing");
    int impostorFrames=0,impostorResults=0,impostorRejected=0;
    QObject::connect(&m,&UsbDeviceManager::frameReceived,[&](auto){++impostorFrames;});
    QObject::connect(&m,&UsbDeviceManager::txResultReceived,[&](auto,auto){++impostorResults;});
    QObject::connect(&m,&UsbDeviceManager::txRejected,[&](auto id,auto){
        if(id==99)++impostorRejected;
    });
    T_CAN_TX_Request pendingBeforeImpostor;
    pendingBeforeImpostor.request_id=99;pendingBeforeImpostor.can_id=0x456;
    m.sendTx(pendingBeforeImpostor);
    check(m.pendingTx_.contains(99),"authorized TX creates genuine pending correlation before impostor");
    auto impostor=ha;impostor.hardwareId=123;
    m.onHello("AUDIT_A",impostor);
    check(!a->hasHello && b->hasHello && m.pendingTx_.contains(99) && m.pendingTx_[99].timedOut &&
          impostorRejected==1,"wrong-ID HELLO invalidates A, emits UNKNOWN and retains physical credit");
    usbv2::TxResult impostorResult;impostorResult.correlation=99;impostorResult.canId=0x456;
    m.onFrame("AUDIT_A",frame());m.onTxResult("AUDIT_A",impostorResult);
    check(impostorFrames==0 && impostorResults==1,
          "session loss emits one UNKNOWN; later unauthenticated RX/result cannot complete again");
    m.onFrame("AUDIT_B",frame(2));
    check(impostorFrames==1 && b->hasHello,"other device remains operational after A identity rejection");
    m.onHello("AUDIT_A",ha);
    check(a->hasHello && m.deviceForBus(0)==a,"fresh valid HELLO restores A after rejection");
    m.onHello("AUDIT_A",ha);check(sessions==3,"identical periodic HELLO must be idempotent");
    int count=0;quint64 last=0;
    QObject::connect(&m,&UsbDeviceManager::frameReceived,[&](const auto& f){++count;last=f.timestamp_us;});
    m.onFrame("AUDIT_B",frame(1));
    m.onFrame("AUDIT_B",frame(2));
    check(count==2,"bus1 and receive-only bus2 reach manager fan-out");
    hb.availableBusMask=2;hb.busCount=1;m.onHello("AUDIT_B",hb);count=0;
    m.onFrame("AUDIT_B",frame(2));check(count==0,"RX on unadvertised bus rejected");
    m.onFrame("AUDIT_A",frame());const auto previous=last;
    ha.bootEpoch++;ha.sessionToken++;m.onHello("AUDIT_A",ha);
    auto rebootFrame=frame();rebootFrame.deltaTimeMs=60000;m.onFrame("AUDIT_A",rebootFrame);
    check(last<previous+60000000ULL,"new session reanchors time and ignores first delta");
    hb.hardwareId=ha.hardwareId;m.onHello("AUDIT_B",hb);
    check(!b->hasHello && a->hasHello,"duplicate hardware across roles invalidates only offender");
    hb.hardwareId=hello(usbv2::Role::CanMulti).hardwareId;m.onHello("AUDIT_B",hb);
    int results=0;QObject::connect(&m,&UsbDeviceManager::txResultReceived,[&](auto,auto){++results;});
    m.pendingPorts_[42]="AUDIT_A";m.pendingBuses_[42]=0;
    m.pendingTx_.insert(42,{"AUDIT_A",0,0x456,ha.hardwareId,
                            ha.bootEpoch,ha.sessionToken,a->sessionGeneration});
    usbv2::TxResult result;result.correlation=42;result.canId=0x456;result.role=usbv2::Role::CanHigh;result.bus=0;result.txBuffer=0;
    m.onTxResult("AUDIT_B",result);
    check(results==0 && m.pendingTx_.contains(42),"wrong device cannot complete genuine pending TX");
    result.canId=0x457;m.onTxResult("AUDIT_A",result);
    check(results==0 && m.pendingTx_.contains(42),"wrong CAN ID cannot complete genuine pending TX");
    result.canId=0x456;m.onTxResult("AUDIT_A",result);
    check(results==1 && !m.pendingTx_.contains(42),"right device and CAN ID complete pending TX once");
    m.pendingPorts_[43]="AUDIT_A";m.pendingBuses_[43]=0;
    m.pendingTx_.insert(43,{"AUDIT_A",0,0x456,ha.hardwareId,
                            ha.bootEpoch,ha.sessionToken,a->sessionGeneration});
    ha.bootEpoch++;ha.sessionToken++;m.onHello("AUDIT_A",ha);
    result.correlation=43;m.onTxResult("AUDIT_A",result);
    check(results==2 && !m.pendingTx_.contains(43),"session replacement emits UNKNOWN; old result cannot complete again");
    m.pendingPorts_[44]="AUDIT_A";m.pendingBuses_[44]=0;
    m.pendingTx_.insert(44,{"AUDIT_A",0,0x456,ha.hardwareId,
                            ha.bootEpoch,ha.sessionToken,a->sessionGeneration});
    int rejected=0;QObject::connect(&m,&UsbDeviceManager::txRejected,[&](auto,auto){++rejected;});
    m.removePort("AUDIT_A");
    check(rejected==1 && m.pendingTx_.contains(44) && m.pendingTx_[44].timedOut && b->hasHello,
          "A removal retains UNKNOWN credit and preserves B session");
    a=fake(m,"AUDIT_A");m.onHello("AUDIT_A",ha);
    result.correlation=44;m.onTxResult("AUDIT_A",result);
    check(results==4 && a->hasHello && b->hasHello && !m.pendingTx_.contains(44),
          "late same-boot result releases retained credit and records evidence without another CAN send");
    m.pendingPorts_.clear();m.pendingBuses_.clear();m.pendingTx_.clear(); // New independent admission/credit fixture.
    for(int i=1;i<=65;++i){T_CAN_TX_Request r;r.request_id=i;r.can_id=0x7DF;m.sendTx(r);}
    check(m.pendingPorts_.size()<=64,"manager enforces 64 unresolved credits");
    UsbDeviceManager creditGate;
    T_CAN_TX_Request creditRequest;creditRequest.request_id=1000;
    creditRequest.can_id=0x7DF;
    for(int i=1;i<=64;++i)
        creditGate.pendingTx_.insert(i,{});
    QString creditReason;
    check(!creditGate.admitTx(creditRequest,creditReason) &&
          creditReason.contains("window is full"),
          "64 unresolved responses reject the next request before rate accounting");
    creditGate.pendingTx_.remove(64);
    creditReason.clear();
    check(creditGate.admitTx(creditRequest,creditReason),
          "releasing one response credit permits the next request");
    UsbDeviceManager bus2Gate;
    auto* bus2Device=fake(bus2Gate,"AUDIT_RX_ONLY");
    auto oldB=hello(usbv2::Role::CanMulti);oldB.capabilities=0x20F;
    bus2Gate.onHello("AUDIT_RX_ONLY",oldB);
    T_CAN_TX_Request bus2Request;bus2Request.request_id=1001;
    bus2Request.bus=2;bus2Request.can_id=0x7DF;
    int bus2Rejects=0;
    QObject::connect(&bus2Gate,&UsbDeviceManager::txRejected,
                     [&](auto id,auto){if(id==1001)++bus2Rejects;});
    bus2Gate.sendTx(bus2Request);
    check(bus2Device->hasHello && bus2Rejects==1 && bus2Gate.pendingTx_.isEmpty(),
          "bus2 TX is rejected without consuming an unresolved response credit");
    bus2Gate.removeDevices();
    if (!m.pendingTx_.isEmpty()) {
        const auto id=m.pendingTx_.cbegin().key();
        m.pendingTx_[id].createdAtMs=m.txClock_.elapsed()-30001;
        const int beforeReject=rejected;m.expirePendingTx();
        check(m.pendingTx_.contains(id) && m.pendingPorts_.contains(id) && m.pendingTx_[id].timedOut &&
              rejected==beforeReject+1,"TX_RESULT timeout emits UNKNOWN but retains physical response credit");
    }
    // Queued sendTx calls are removed by worker destruction below, never executed.
    m.removeDevices();
    QThread thread;thread.start();m.moveToThread(&thread);
    bool affinity=false;
    QMetaObject::invokeMethod(&m,[&]{affinity=m.discoveryTimer_.thread()==m.thread();m.moveToThread(app.thread());},Qt::BlockingQueuedConnection);
    thread.quit();thread.wait();
    check(affinity,"discovery timer follows manager into network thread");
    UsbDeviceManager oldBoard;auto* oldA=fake(oldBoard,"AUDIT_COM12");
    auto oldHello=hello(usbv2::Role::CanHigh);
    oldHello.hardwareId=220934581979496ULL;
    oldBoard.onHello("AUDIT_COM12",oldHello);
    check(!oldA->hasHello,"stale historical A eFuse ID is not production-authorized");
    oldHello.hardwareId=44785001633520ULL;
    oldBoard.onHello("AUDIT_COM12",oldHello);
    check(oldA->hasHello && oldBoard.deviceForBus(0)==oldA,
          "current A ID binds by HELLO on arbitrary COM name");
    oldBoard.removeDevices();
    UsbSerialWorker worker("AUDIT_NEVER_OPENED");worker.hello_=ha;worker.hasHello_=true;worker.stop();
    check(!worker.hasHello_,"stop on closed/failed port clears HELLO authorization");
    check(UsbSerialWorker::kRuntimeBaud==1000000 &&
          worker.serial_->baudRate()==1000000,
          "both roles use the authoritative 1-Mbaud runtime without fallback");
    UsbSerialWorker baudWorker("AUDIT_BAUD");baudWorker.clock_.start();
    std::array<std::uint8_t,usbv2::kControlMaxSize> helloWire{};
    std::size_t helloSize=0;usbv2::encodeHello(hello(usbv2::Role::CanMulti),helloWire,helloSize);
    usbv2::Control helloControl;usbv2::decodeControl(helloWire.data(),helloSize,helloControl);
    baudWorker.activeBaud_=1500000;baudWorker.handleControl(helloControl);
    check(!baudWorker.hasHello_,"HELLO cannot authorize at obsolete 1.5-Mbaud setting");
    baudWorker.activeBaud_=1000000;baudWorker.handleControl(helloControl);
    check(baudWorker.hasHello_,"B HELLO authorizes at shared 1-Mbaud runtime");
    UsbSerialWorker aBaudWorker("AUDIT_A_BAUD");aBaudWorker.clock_.start();
    aBaudWorker.activeBaud_=1000000;
    usbv2::encodeHello(hello(usbv2::Role::CanHigh),helloWire,helloSize);
    usbv2::decodeControl(helloWire.data(),helloSize,helloControl);
    aBaudWorker.handleControl(helloControl);
    check(aBaudWorker.hasHello_,"A HELLO also authorizes at shared 1-Mbaud runtime");
    UsbSerialWorker prefixWorker("AUDIT_874_ZERO_PREFIX");
    prefixWorker.clock_.start();prefixWorker.activeBaud_=1000000;
    int prefixFrames=0;QStringList prefixEvents;
    QObject::connect(&prefixWorker,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++prefixFrames;});
    QObject::connect(&prefixWorker,&UsbSerialWorker::diagnostic,
                     [&](auto,const QString& event){prefixEvents << event;});
    for(int i=0;i<874;++i)prefixWorker.ingestByte(0,0);
    for(std::size_t i=0;i<helloSize;++i)prefixWorker.ingestByte(helloWire[i],1);
    std::array<std::uint8_t,usbv2::kCanRxSize> prefixCan{};
    usbv2::encodeCanRx(frame(),prefixCan);
    for(auto byte:prefixCan)prefixWorker.ingestByte(byte,189);
    check(prefixEvents.isEmpty() && prefixWorker.rxDiagnosticTimer_->interval()==10000,
          "A6 diagnostics are bounded to ten-second intervals, not per frame");
    prefixWorker.publishRxDiagnostics();
    check(prefixWorker.hasHello_ && prefixFrames==1 &&
          prefixEvents.size()==1 &&
          prefixEvents[0].contains(QString("rx_bytes=%1").arg(874+helloSize+prefixCan.size())) &&
          prefixEvents[0].contains("forwarded bus0=1") &&
          prefixEvents[0].contains("junk_bytes=874"),
          "874 zero bytes then valid A HELLO and CAN0 pass with bounded counters");
    UsbSerialWorker bootWorker("AUDIT_BOOT_JUNK");bootWorker.clock_.start();
    bootWorker.activeBaud_=1000000;
    for(auto byte:std::array<std::uint8_t,6>{0,0xA7,0xFF,96,0,0x11})
        bootWorker.ingestByte(byte,0);
    for(std::size_t i=0;i<helloSize;++i)bootWorker.ingestByte(helloWire[i],1);
    check(bootWorker.hasHello_ && !bootWorker.streamFaulted_,
          "initial junk and invalid A7 header recover into valid HELLO");
    UsbSerialWorker faultWorker("AUDIT_A7_CRC");faultWorker.clock_.start();
    faultWorker.activeBaud_=1000000;
    faultWorker.hasHello_=true;faultWorker.hello_=hello(usbv2::Role::CanHigh);
    int faultFrames=0,faultCloses=0;
    QObject::connect(&faultWorker,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++faultFrames;});
    QObject::connect(&faultWorker,&UsbSerialWorker::closed,
                     [&](auto){++faultCloses;});
    std::array<std::uint8_t,usbv2::kCanRxSize> embeddedCan{};
    usbv2::encodeCanRx(frame(),embeddedCan);
    usbv2::Control damagedHealth;damagedHealth.type=usbv2::Type::Health;
    damagedHealth.role=usbv2::Role::CanHigh;damagedHealth.payloadLength=84;
    damagedHealth.payload[0]=2;
    std::copy(embeddedCan.begin(),embeddedCan.end(),damagedHealth.payload.begin()+4);
    std::array<std::uint8_t,usbv2::kControlMaxSize> damagedWire{};
    std::size_t damagedSize=0;usbv2::encodeControl(damagedHealth,damagedWire,damagedSize);
    damagedWire[damagedSize-1]^=1;
    for(std::size_t i=0;i<damagedSize;++i)faultWorker.ingestByte(damagedWire[i],2);
    check(faultWorker.streamFaulted_ && !faultWorker.hasHello_ &&
          faultFrames==0 && faultCloses==1,
          "CRC-bad A7 containing valid A6 closes session without phantom CAN_RX");
    for(auto byte:embeddedCan)faultWorker.ingestByte(byte,3);
    check(faultFrames==0,"no CAN_RX passes while corrupt-control session is quarantined");
    faultWorker.stop();faultWorker.clock_.start();faultWorker.activeBaud_=1000000;
    for(std::size_t i=0;i<helloSize;++i)faultWorker.ingestByte(helloWire[i],4);
    for(auto byte:embeddedCan)faultWorker.ingestByte(byte,5);
    check(faultWorker.hasHello_ && faultFrames==1,
          "fresh HELLO after simulated discovery reconnect restores valid CAN_RX");
    UsbSerialWorker timedControl("AUDIT_A7_TIMEOUT");timedControl.clock_.start();
    timedControl.activeBaud_=1000000;
    timedControl.hasHello_=true;timedControl.hello_=hello(usbv2::Role::CanHigh);
    int timeoutFrames=0,timeoutCloses=0;
    QObject::connect(&timedControl,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++timeoutFrames;});
    QObject::connect(&timedControl,&UsbSerialWorker::closed,
                     [&](auto){++timeoutCloses;});
    for(std::size_t i=0;i<8;++i)timedControl.ingestByte(damagedWire[i],0);
    timedControl.receiveStartedMs_=timedControl.clock_.elapsed()-251;
    timedControl.expireParsers();
    for(auto byte:embeddedCan)timedControl.ingestByte(byte,300);
    check(timedControl.streamFaulted_ && !timedControl.hasHello_ &&
          timeoutFrames==0 && timeoutCloses==1,
          "timer-expired partial A7 cannot expose a late embedded A6");
    timedControl.stop();timedControl.clock_.start();timedControl.activeBaud_=1000000;
    for(std::size_t i=0;i<helloSize;++i)timedControl.ingestByte(helloWire[i],0);
    for(auto byte:embeddedCan)timedControl.ingestByte(byte,1);
    check(timedControl.hasHello_ && timeoutFrames==1,
          "fresh HELLO after timed-out control restores normal CAN_RX");
    UsbSerialWorker byteExpiry("AUDIT_A7_BYTE_TIMEOUT");byteExpiry.clock_.start();
    byteExpiry.activeBaud_=1000000;
    byteExpiry.hasHello_=true;byteExpiry.hello_=hello(usbv2::Role::CanHigh);
    int byteExpiryFrames=0;
    QObject::connect(&byteExpiry,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++byteExpiryFrames;});
    for(std::size_t i=0;i<8;++i)byteExpiry.ingestByte(damagedWire[i],0);
    for(auto byte:embeddedCan)
        byteExpiry.ingestByte(byte,usbv2::kIncompleteTimeoutMs+1);
    check(byteExpiry.streamFaulted_ && byteExpiryFrames==0,
          "byte-arrival expiry of partial A7 cannot emit embedded A6");
    UsbSerialWorker bootTimeout("AUDIT_BOOT_TIMEOUT");bootTimeout.clock_.start();
    bootTimeout.activeBaud_=1000000;
    for(std::size_t i=0;i<8;++i)bootTimeout.ingestByte(damagedWire[i],0);
    bootTimeout.receiveStartedMs_=bootTimeout.clock_.elapsed()-251;
    bootTimeout.expireParsers();
    for(std::size_t i=0;i<helloSize;++i)bootTimeout.ingestByte(helloWire[i],1);
    check(bootTimeout.hasHello_ && !bootTimeout.streamFaulted_,
          "pre-HELLO incomplete A7 timeout still recovers at a valid HELLO");
    UsbSerialWorker canTimeout("AUDIT_A6_TIMEOUT");canTimeout.clock_.start();
    canTimeout.activeBaud_=1000000;
    canTimeout.hasHello_=true;canTimeout.hello_=hello(usbv2::Role::CanHigh);
    int canTimeoutFrames=0;
    QObject::connect(&canTimeout,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++canTimeoutFrames;});
    for(std::size_t i=0;i<6;++i)canTimeout.ingestByte(embeddedCan[i],0);
    for(auto byte:embeddedCan)
        canTimeout.ingestByte(byte,usbv2::kIncompleteTimeoutMs+1);
    check(!canTimeout.streamFaulted_ && canTimeout.hasHello_ &&
          canTimeoutFrames==1,
          "partial A6 timeout retains bytewise recovery for a following frame");
    check(m.discoveryTimer_.interval()==5000,
          "discovery retries a closed/faulted serial worker every five seconds");
    UsbSerialWorker shortWriter("AUDIT_SHORT");shortWriter.clock_.start();
    shortWriter.writable_=[]{return true;};
    QByteArray written;int calls=0;
    shortWriter.writer_=[&](const QByteArray& bytes)->qint64 {
        const int n=++calls==1?3:bytes.size();written+=bytes.left(n);return n;
    };
    std::array<std::uint8_t,usbv2::kControlMaxSize> sample{};
    for(int i=0;i<10;++i)sample[i]=std::uint8_t(i+1);
    shortWriter.writeControl(sample,10,77);shortWriter.flushWrites();
    check(written==QByteArray(reinterpret_cast<const char*>(sample.data()),10) &&
          !shortWriter.writeActive_,"short serial write resumes without duplicated bytes");
    UsbSerialWorker zeroWriter("AUDIT_ZERO");zeroWriter.clock_.start();
    zeroWriter.writable_=[]{return true;};zeroWriter.writer_=[](const QByteArray&)->qint64{return 0;};
    int writeRejects=0;QObject::connect(&zeroWriter,&UsbSerialWorker::txRejected,
                                      [&](auto,auto){++writeRejects;});
    zeroWriter.writeControl(sample,10,78);zeroWriter.flushWrites();zeroWriter.flushWrites();
    check(writeRejects==1 && zeroWriter.writeQueue_.isEmpty() && !zeroWriter.writeActive_,
          "zero serial writes exhaust bounded retries and release correlation");
    UsbSerialWorker errorWriter("AUDIT_ERROR");errorWriter.clock_.start();
    errorWriter.writable_=[]{return true;};errorWriter.writer_=[](const QByteArray&)->qint64{return -1;};
    int errors=0;QObject::connect(&errorWriter,&UsbSerialWorker::txRejected,
                                  [&](auto,auto){++errors;});
    errorWriter.writeControl(sample,10,79);errorWriter.flushWrites();errorWriter.flushWrites();
    check(errors==1 && !errorWriter.writeActive_,"serial error has bounded retries and releases correlation");
    UsbSerialWorker budget("AUDIT_BUDGET");budget.clock_.start();
    int closed=0;QObject::connect(&budget,&UsbSerialWorker::closed,[&](auto){++closed;});
    bool within=true;for(int i=0;i<4;++i)within &= budget.admitIncomingControl(50);
    check(within && budget.controlBytesInWindow_==200,"device control budget admits exactly 200 wire bytes");
    check(!budget.admitIncomingControl(1) && closed==1 && budget.controlBudgetViolated_,
          "201st rolling control byte closes session fail-closed");
    // Firmware charges controls when queued. A 30 ms UART/driver delay can
    // deliver the previous HEALTH beside the next HELLO + HEALTH (234 bytes
    // for B) even though the producer admitted each record under its budget.
    UsbSerialWorker boundary("AUDIT_CONTROL_BOUNDARY");boundary.clock_.start();
    boundary.hasHello_=true;boundary.hello_=hello(usbv2::Role::CanMulti);
    int boundaryClosed=0,boundaryFrames=0;
    QStringList boundaryDiagnostics;
    QObject::connect(&boundary,&UsbSerialWorker::closed,
                     [&](auto){++boundaryClosed;});
    QObject::connect(&boundary,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++boundaryFrames;});
    QObject::connect(&boundary,&UsbSerialWorker::diagnostic,
                     [&](auto,const QString& message){boundaryDiagnostics<<message;});
    usbv2::Control boundaryHealth;
    boundaryHealth.type=usbv2::Type::Health;
    boundaryHealth.role=usbv2::Role::CanMulti;
    boundaryHealth.bus=1;
    boundaryHealth.payloadLength=84;
    boundaryHealth.payload[0]=2;
    std::array<std::uint8_t,usbv2::kControlMaxSize> healthWire{},boundaryHelloWire{};
    std::array<std::uint8_t,usbv2::kCanRxSize> canWire{};
    std::size_t healthSize=0,boundaryHelloSize=0;
    const bool healthReady=usbv2::encodeControl(boundaryHealth,healthWire,healthSize);
    const bool helloReady=usbv2::encodeHello(
        hello(usbv2::Role::CanMulti),boundaryHelloWire,boundaryHelloSize);
    for(std::size_t i=0;i<healthSize;++i)boundary.ingestByte(healthWire[i],0);
    for(std::size_t i=0;i<boundaryHelloSize;++i)boundary.ingestByte(boundaryHelloWire[i],0);
    for(std::size_t i=0;i<healthSize;++i)boundary.ingestByte(healthWire[i],0);
    const bool canReady=usbv2::encodeCanRx(frame(1,77),canWire);
    for(auto byte:canWire)boundary.ingestByte(byte,0);
    boundary.publishRxDiagnostics();
    check(healthReady && helloReady && canReady && healthSize==92 &&
          boundaryHelloSize==50 && boundaryClosed==0 && boundary.hasHello_ &&
          boundaryFrames==1 && boundary.controlBytesInWindow_==142 &&
          std::any_of(boundaryDiagnostics.cbegin(),boundaryDiagnostics.cend(),
              [](const QString& message)
              { return message.contains("discarded_health_budget=1"); }),
          "late HEALTH at 200-byte boundary cannot interrupt CAN-B reception");
    // Enqueue-time admission can send H@0, H@1000, ERROR@1001 legally.
    // A delayed first H makes all 212 wire bytes arrive within one host second.
    UsbSerialWorker errorBoundary("AUDIT_ERROR_BOUNDARY");
    errorBoundary.clock_.start();errorBoundary.hasHello_=true;
    errorBoundary.hello_=hello(usbv2::Role::CanMulti);
    int errorBoundaryClosed=0,errorBoundaryEvents=0,errorBoundaryFrames=0;
    QObject::connect(&errorBoundary,&UsbSerialWorker::closed,
                     [&](auto){++errorBoundaryClosed;});
    QObject::connect(&errorBoundary,&UsbSerialWorker::errorReceived,
                     [&](auto,auto,auto){++errorBoundaryEvents;});
    QObject::connect(&errorBoundary,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++errorBoundaryFrames;});
    for(int repeat=0;repeat<2;++repeat)
        for(std::size_t i=0;i<healthSize;++i)
            errorBoundary.ingestByte(healthWire[i],0);
    usbv2::Control event;
    event.type=usbv2::Type::Error;event.role=usbv2::Role::CanMulti;
    event.bus=1;event.payloadLength=20;event.payload[0]=1;event.payload[1]=5;
    std::array<std::uint8_t,usbv2::kControlMaxSize> eventWire{};
    std::size_t eventSize=0;
    const bool eventReady=usbv2::encodeControl(event,eventWire,eventSize);
    for(std::size_t i=0;i<eventSize;++i)
        errorBoundary.ingestByte(eventWire[i],0);
    for(auto byte:canWire)errorBoundary.ingestByte(byte,0);
    check(eventReady && eventSize==28 && errorBoundaryClosed==0 &&
          errorBoundaryEvents==1 && errorBoundaryFrames==1 &&
          errorBoundary.hasHello_ && errorBoundary.rxAdmittedControlBursts_==1,
          "late HEALTH pair followed by valid ERROR preserves session and CAN RX");
    // Seven 28-byte replies in a producer second fit (196 bytes). A reply
    // from the next producer window may join them at the receiver after jitter.
    UsbSerialWorker resultBoundary("AUDIT_RESULT_BOUNDARY");
    resultBoundary.clock_.start();resultBoundary.hasHello_=true;
    resultBoundary.hello_=hello(usbv2::Role::CanMulti);
    int resultBoundaryClosed=0,resultBoundaryResults=0,resultBoundaryFrames=0;
    QObject::connect(&resultBoundary,&UsbSerialWorker::closed,
                     [&](auto){++resultBoundaryClosed;});
    QObject::connect(&resultBoundary,&UsbSerialWorker::txResultReceived,
                     [&](auto,auto){++resultBoundaryResults;});
    QObject::connect(&resultBoundary,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++resultBoundaryFrames;});
    usbv2::Control reply;
    reply.type=usbv2::Type::TxResult;reply.role=usbv2::Role::CanMulti;
    reply.bus=1;reply.payloadLength=20;reply.payload[8]=0x23;reply.payload[9]=1;
    bool repliesReady=true;
    for(int correlation=1;correlation<=8;++correlation)
    {
        usbv2::TxRequest outstanding;outstanding.correlation=correlation;outstanding.bus=1;outstanding.raw.id=0x123;
        outstanding.bootEpoch=resultBoundary.hello_.bootEpoch;outstanding.sessionToken=resultBoundary.hello_.sessionToken;
        resultBoundary.outstanding_.insert(correlation,outstanding);
        reply.payload[0]=static_cast<std::uint8_t>(correlation);
        std::size_t replySize=0;
        repliesReady &= usbv2::encodeControl(reply,eventWire,replySize);
        for(std::size_t i=0;i<replySize;++i)
            resultBoundary.ingestByte(eventWire[i],0);
    }
    for(auto byte:canWire)resultBoundary.ingestByte(byte,0);
    check(repliesReady && resultBoundaryClosed==0 &&
          resultBoundaryResults==8 && resultBoundaryFrames==1 &&
          resultBoundary.hasHello_ && resultBoundary.rxAdmittedControlBursts_==1 &&
          resultBoundary.controlByteTimes_.size()==7 &&
          resultBoundary.controlBytesInWindow_==196,
          "valid TX results crossing producer windows preserve CAN and bounded accounting");
    // Neither malformed nor foreign-role controls may use the burst exception.
    for(int invalidCase=0;invalidCase<5;++invalidCase)
    {
        UsbSerialWorker invalidControl("AUDIT_INVALID_BURST_CONTROL");
        invalidControl.clock_.start();invalidControl.hasHello_=true;
        invalidControl.hello_=hello(usbv2::Role::CanMulti);
        int invalidClosed=0;
        QObject::connect(&invalidControl,&UsbSerialWorker::closed,
                         [&](auto){++invalidClosed;});
        invalidControl.admitIncomingControl(200);
        auto invalid=(invalidCase==2 || invalidCase==3)?reply:event;
        if(invalidCase==0)invalid.payload[2]=1;
        if(invalidCase==1){invalid.role=usbv2::Role::CanHigh;invalid.bus=0;}
        if(invalidCase==2)invalid.payload[0]=0;
        if(invalidCase==3){invalid.bus=2;invalid.payload[6]=1;}
        if(invalidCase==4)invalid.bus=0;
        std::size_t invalidSize=0;
        const bool ready=usbv2::encodeControl(invalid,eventWire,invalidSize);
        for(std::size_t i=0;i<invalidSize;++i)
            invalidControl.ingestByte(eventWire[i],0);
        const bool resultCase=invalidCase==2||invalidCase==3;
        check(ready && (resultCase?(invalidClosed==0&&invalidControl.hasHello_):(invalidClosed==1&&!invalidControl.hasHello_)),
              resultCase?"invalid TX_RESULT is ignored without closing valid RX session":"invalid or foreign over-budget control still invalidates session");
    }
    UsbSerialWorker helloBoundary("AUDIT_HELLO_BOUNDARY");
    helloBoundary.clock_.start();
    helloBoundary.hasHello_=true;
    helloBoundary.hello_=hello(usbv2::Role::CanMulti);
    int helloBoundaryClosed=0,helloBoundaryFrames=0;
    QStringList helloBoundaryDiagnostics;
    QObject::connect(&helloBoundary,&UsbSerialWorker::closed,
                     [&](auto){++helloBoundaryClosed;});
    QObject::connect(&helloBoundary,&UsbSerialWorker::frameReceived,
                     [&](auto,auto){++helloBoundaryFrames;});
    QObject::connect(&helloBoundary,&UsbSerialWorker::diagnostic,
                     [&](auto,const QString& message){helloBoundaryDiagnostics<<message;});
    for(int repeat=0;repeat<2;++repeat)
        for(std::size_t i=0;i<healthSize;++i)
            helloBoundary.ingestByte(healthWire[i],0);
    for(std::size_t i=0;i<boundaryHelloSize;++i)
        helloBoundary.ingestByte(boundaryHelloWire[i],0);
    for(auto byte:canWire)helloBoundary.ingestByte(byte,0);
    helloBoundary.publishRxDiagnostics();
    check(helloBoundaryClosed==0 && helloBoundary.hasHello_ &&
          helloBoundaryFrames==1 && helloBoundary.controlBytesInWindow_==184 &&
          std::any_of(helloBoundaryDiagnostics.cbegin(),
              helloBoundaryDiagnostics.cend(),[](const QString& message)
              { return message.contains("discarded_repeat_hello_budget=1"); }),
          "late duplicate HELLO at 200-byte boundary cannot interrupt CAN-B reception");
    UsbSerialWorker changedHelloBoundary("AUDIT_CHANGED_HELLO_BOUNDARY");
    changedHelloBoundary.clock_.start();
    changedHelloBoundary.hasHello_=true;
    changedHelloBoundary.hello_=hello(usbv2::Role::CanMulti);
    int changedHelloClosed=0;
    QObject::connect(&changedHelloBoundary,&UsbSerialWorker::closed,
                     [&](auto){++changedHelloClosed;});
    for(int repeat=0;repeat<2;++repeat)
        for(std::size_t i=0;i<healthSize;++i)
            changedHelloBoundary.ingestByte(healthWire[i],0);
    auto changedHello=hello(usbv2::Role::CanMulti);
    ++changedHello.bootEpoch;
    std::array<std::uint8_t,usbv2::kControlMaxSize> changedHelloWire{};
    std::size_t changedHelloSize=0;
    const bool changedHelloReady=usbv2::encodeHello(
        changedHello,changedHelloWire,changedHelloSize);
    for(std::size_t i=0;i<changedHelloSize;++i)
        changedHelloBoundary.ingestByte(changedHelloWire[i],0);
    check(changedHelloReady && changedHelloClosed==1 &&
          !changedHelloBoundary.hasHello_,
          "new HELLO beyond control budget still closes the old session");
    UsbSerialWorker invalidHealthBoundary("AUDIT_INVALID_HEALTH_BOUNDARY");
    invalidHealthBoundary.clock_.start();
    invalidHealthBoundary.hasHello_=true;
    invalidHealthBoundary.hello_=hello(usbv2::Role::CanMulti);
    int invalidHealthClosed=0;
    QObject::connect(&invalidHealthBoundary,&UsbSerialWorker::closed,
                     [&](auto){++invalidHealthClosed;});
    for(int repeat=0;repeat<2;++repeat)
        for(std::size_t i=0;i<healthSize;++i)
            invalidHealthBoundary.ingestByte(healthWire[i],0);
    auto invalidHealth=boundaryHealth;
    invalidHealth.payload[2]=1; // Reserved byte: valid CRC, invalid HEALTH shape.
    std::array<std::uint8_t,usbv2::kControlMaxSize> invalidHealthWire{};
    std::size_t invalidHealthSize=0;
    const bool invalidHealthReady=usbv2::encodeControl(
        invalidHealth,invalidHealthWire,invalidHealthSize);
    for(std::size_t i=0;i<invalidHealthSize;++i)
        invalidHealthBoundary.ingestByte(invalidHealthWire[i],0);
    check(invalidHealthReady && invalidHealthClosed==1 &&
          invalidHealthBoundary.controlBudgetViolated_,
          "malformed HEALTH beyond control budget remains fail-closed");
    UsbSerialWorker rolling("AUDIT_ROLLING");rolling.clock_.start();
    rolling.controlByteTimes_.enqueue({-1001,150});rolling.controlBytesInWindow_=150;
    check(rolling.admitIncomingControl(100) && rolling.controlBytesInWindow_==100,
          "expired control bytes release rolling-window allowance");
}
static void brokerTests() {
    CAN_TX_Broker b;b.set_tx_mask(7);int sent=0;QObject::connect(&b,&CAN_TX_Broker::request_ready,[&](auto){++sent;});
    QElapsedTimer time;time.start();
    for(int i=0;i<8;++i)b.submit(DiagnosticSource::Gvret,i,0,0,0x7DF,QByteArray(),0);
    spin(20);check(sent<=7,"at most seven TX requests within rolling 1000ms");
    T_CAN_TX_Result r;const auto ids=b.pending.keys();for(auto id:ids){r.request_id=id;b.accept_result(r,0);}
    check(b.used_ids.size()==0,"completed correlations do not remain in lifetime growing set");
}
static void storageTests() {
    QTemporaryDir dir;const auto path=dir.filePath("v3.sqlite");
    BOUNDED_Ring<T_STORED_CAN_Frame> ring(16);CAN_Frame_Logger log(&ring);
    QStringList errors;QObject::connect(&log,&CAN_Frame_Logger::storage_error,[&](auto e){errors<<e;});
    log.start(path,"old");T_CAN_STREAM_Epoch e;e.epoch_id=1;log.register_epoch(e);
    T_STORED_CAN_Frame f;f.epoch_id=1;f.frame.can_id=0x123;ring.push_drop_oldest(f);log.drain();
    T_CAN_BUS_Lifecycle life;log.register_bus_lifecycle(life,1,0);log.stop();
    auto db=QSqlDatabase::addDatabase("QSQLITE","audit-fixture");db.setDatabaseName(path);db.open();
    QSqlQuery q(db);q.exec("SELECT sql FROM sqlite_master WHERE type='table' AND name='can_bus_lifecycle'");q.next();
    QString oldTable=q.value(0).toString().replace("BETWEEN 0 AND 2","BETWEEN 0 AND 1");
    bool fixture=db.transaction();
    fixture &= q.exec("DROP INDEX can_lifecycle_time_index");
    fixture &= q.exec("ALTER TABLE can_bus_lifecycle RENAME TO saved_lifecycle");
    fixture &= q.exec(oldTable);
    fixture &= q.exec("INSERT INTO can_bus_lifecycle SELECT * FROM saved_lifecycle");
    fixture &= q.exec("DROP TABLE saved_lifecycle");
    fixture &= q.exec("CREATE INDEX can_lifecycle_time_index ON can_bus_lifecycle(session_id,computer_time_ms)");
    q.exec("SELECT sql FROM sqlite_master WHERE type='trigger' AND name='can_frames_validate_insert'");q.next();
    QString trigger=q.value(0).toString().replace("BETWEEN 0 AND 2","BETWEEN 0 AND 1");q.finish();
    fixture &= q.exec("DROP TRIGGER can_frames_validate_insert");fixture &= q.exec(trigger);
    fixture &= q.exec("PRAGMA user_version=3");fixture &= db.commit();check(fixture,"construct existing v3 fixture with retained rows/old restrictions");
    log.start(path,"new");check(log.ready(),"reopen existing v3 database");
    q.exec("SELECT COUNT(*) FROM can_frames WHERE session_id='old'");q.next();bool preserved=q.value(0).toInt()==1;
    q.exec("SELECT COUNT(*) FROM can_bus_lifecycle WHERE session_id='old'");q.next();preserved &= q.value(0).toInt()==1;
    check(preserved,"v3 migration preserves old frame and lifecycle");q.finish();
    log.register_epoch(e);f.frame.bus=2;ring.push_drop_oldest(f);log.drain();life.bus=2;log.register_bus_lifecycle(life,1,0);
    q.exec("SELECT COUNT(*) FROM can_frames WHERE bus=2");q.next();check(q.value(0).toInt()==1,"v3 trigger replaced: bus2 RX inserts after reopen");q.finish();
    const int before=errors.size();log.register_bus_lifecycle(life,0,0);
    check(errors.size()==before,"production manager epoch=0 lifecycle persists");
    log.stop();
    // Force failure inside the transactional migration, then verify rollback.
    q.exec("PRAGMA user_version=3");q.exec("PRAGMA ignore_check_constraints=ON");
    q.exec("UPDATE can_bus_lifecycle SET event=99 WHERE session_id='old'");
    q.exec("PRAGMA ignore_check_constraints=OFF");q.finish();
    log.start(path,"rollback");check(!log.ready(),"injected migration CHECK failure prevents readiness");log.stop();
    q.exec("PRAGMA user_version");q.next();bool rollback=q.value(0).toInt()==3;q.finish();
    q.exec("SELECT COUNT(*) FROM can_bus_lifecycle WHERE event=99");q.next();rollback &= q.value(0).toInt()==1;q.finish();
    check(rollback,"failed migration preserves schema version and original row");
    q=QSqlQuery();db.close();db=QSqlDatabase();QSqlDatabase::removeDatabase("audit-fixture");
}
static void audioTests() {
    AudioMediaSnapshot snapshot;
    check(!AudioServiceClient::parseStatusMedia(QJsonObject{{"media",QJsonObject{{"title",42}}}},snapshot),"wrong JSON field type rejected");
    QTcpServer server;server.listen(QHostAddress::LocalHost,0);AudioServiceClient client;
    client.setBaseUrl(QUrl(QString("http://127.0.0.1:%1/api/v1").arg(server.serverPort())));
    QStringList paths;int accepted=0,finished=0,unavailable=0;
    QObject::connect(&client,&AudioServiceClient::commandAccepted,[&](auto,auto){++accepted;});
    QObject::connect(&client,&AudioServiceClient::commandFinished,[&](auto,auto,auto state){
        if(state=="Succeeded")++finished;
    });
    QObject::connect(&client,&AudioServiceClient::artworkUnavailable,[&](auto){++unavailable;});
    QObject::connect(&server,&QTcpServer::newConnection,[&]{
        while(server.hasPendingConnections()){
            auto* socket=server.nextPendingConnection();
            QObject::connect(socket,&QTcpSocket::readyRead,socket,[&,socket]{
                const auto request=socket->readAll();const auto path=request.split(' ').value(1);paths<<QString::fromLatin1(path);
                QByteArray body="{\"commandId\":\"audit-command\",\"state\":\"Accepted\"}";
                QByteArray code="202 Accepted";
                if(path.contains("/commands/")){body="{\"state\":\"Succeeded\"}";code="200 OK";}
                if(path.endsWith("/artwork")){body="";code="404 Not Found";}
                socket->write("HTTP/1.1 "+code+"\r\nContent-Type: application/json\r\nContent-Length: "+QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);
                socket->disconnectFromHost();
            });
            QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
        }
    });
    client.postCommand("playback/play");client.requestArtwork();spin(1100);
    check(accepted==1,"loopback mock accepts commandId");
    check(unavailable==1,"artwork 404 emits unavailable");
    check(paths.contains("/api/v1/commands/audit-command"),"accepted command is polled for terminal result");
    check(finished==1,"terminal command state reaches client signal");
    // Do not call the real Audio Service.
    server.close();int failed=0;QObject::connect(&client,&AudioServiceClient::requestFailed,[&](auto,auto){++failed;});
    client.requestStatus();spin(100);check(failed>0,"connection refused emits failure without blocking");
    client.startEventStream(QUrl(QString("ws://127.0.0.1:%1/events").arg(server.serverPort())));
    spin(100);check(client.reconnectTimer_.isActive(),"failed websocket schedules bounded reconnect");
    client.stopEventStream();check(!client.reconnectTimer_.isActive(),"manual websocket stop cancels reconnect");
}
static void workerSerializationRate() {
    UsbSerialWorker worker("FAKE_SERIALIZATION_RATE");worker.clock_.start();
    worker.hasHello_=true;worker.hello_=hello(usbv2::Role::CanHigh);worker.writable_=[]{return true;};
    QVector<qint64> starts;int calls=0,failures=0;
    QObject::connect(&worker,&UsbSerialWorker::txWriteFailed,[&](auto,auto,auto){++failures;});
    worker.writer_=[&](const QByteArray& bytes)->qint64{
        ++calls;
        if(bytes.size()==42)starts.append(worker.writeRateClock_.nsecsElapsed());
        return calls==8?2:bytes.size();
    };
    usbv2::TxRequest request;request.bus=0;request.bootEpoch=worker.hello_.bootEpoch;
    request.sessionToken=worker.hello_.sessionToken;request.raw.id=0x123;request.raw.dlc=1;
    for(int n=1;n<=8;++n){request.correlation=n;worker.sendTx(request);}
    check(starts.size()==7,"worker defers eighth actual UART serialization instead of locally rejecting");
    spin(1100);
    check(starts.size()==8&&starts[7]-starts[0]>=1000000000LL,
          "actual first-positive UART serialization respects rolling seven per second");
    check(calls==9&&!worker.writeActive_&&worker.writeQueue_.isEmpty()&&failures==0,
          "paced partial record completes its remainder once and rate waiting is not a serial stall");
}
static void workerRebootCredits() {
    UsbSerialWorker worker("FAKE_REBOOT");worker.clock_.start();worker.activeBaud_=1000000;
    worker.writable_=[]{return true;};int writes=0;
    worker.writer_=[&](const QByteArray& bytes)->qint64{++writes;return bytes.size();};
    auto h=hello(usbv2::Role::CanHigh);
    const auto deliver=[&](const usbv2::Hello& candidate){
        std::array<std::uint8_t,usbv2::kControlMaxSize> wire{};std::size_t size=0;
        usbv2::encodeHello(candidate,wire,size);usbv2::Control control;
        usbv2::decodeControl(wire.data(),size,control);worker.handleControl(control);
    };
    deliver(h);
    usbv2::TxRequest request;request.bus=0;request.bootEpoch=h.bootEpoch;
    request.sessionToken=h.sessionToken;request.raw.id=0x123;request.raw.dlc=1;
    for(int n=1;n<=64;++n){
        // Simulate separate admitted one-second producer windows; the worker
        // itself now paces real first-positive writes as well as holding credits.
        if(n>1&&(n-1)%7==0)for(auto& at:worker.txWriteTimesNs_)at-=1000000000LL;
        request.correlation=n;worker.sendTx(request);
    }
    check(worker.outstanding_.size()==64&&writes==64,"worker holds 64 physical credits before close");
    worker.controlByteTimes_.clear();worker.controlBytesInWindow_=200;
    check(!worker.admitIncomingControl(1)&&!worker.hasHello_,"budget-close removes HELLO authority");
    // Same reset performed by reopen, without touching a real serial endpoint.
    const auto reopen=[&]{worker.controlBudgetViolated_=false;worker.controlByteTimes_.clear();worker.controlBytesInWindow_=0;worker.hasHello_=false;worker.hello_={};};
    reopen();deliver(h);request.correlation=65;worker.sendTx(request);
    check(worker.outstanding_.size()==64&&writes==64,"same boot keeps UNKNOWN physical credits and never replays");
    worker.controlBytesInWindow_=200;worker.admitIncomingControl(1);reopen();
    ++h.bootEpoch;++h.sessionToken;deliver(h);
    request.bootEpoch=h.bootEpoch;request.sessionToken=h.sessionToken;request.correlation=66;worker.sendTx(request);
    check(worker.outstanding_.size()==1&&writes==65,"new proven boot releases previous credits before new TX");
    // Old and duplicate evidence cannot release the new request.
    usbv2::Control control;control.type=usbv2::Type::TxResult;
    control.role=usbv2::Role::CanHigh;control.bus=0;control.payloadLength=20;
    control.payload[0]=1;control.payload[8]=0x23;control.payload[9]=1;
    worker.handleControl(control);worker.handleControl(control);
    check(worker.outstanding_.size()==1,"late duplicate result does not release unrelated new-boot credit");
    worker.failWrites("injected disconnected writer");reopen();deliver(h);
    check(worker.outstanding_.size()==1&&writes==65,"writer disconnect and same-boot reconnect retain written UNKNOWN without replay");
    control.payload[0]=66;worker.handleControl(control);worker.handleControl(control);
    check(worker.outstanding_.isEmpty(),"matching terminal reply releases exactly one physical credit");

    UsbDeviceManager manager;auto* device=fake(manager,"FAKE_LAYERED_REBOOT");auto* layered=device->worker;
    layered->clock_.start();layered->activeBaud_=1000000;layered->writable_=[]{return true;};int layeredWrites=0;
    layered->writer_=[&](const QByteArray& bytes)->qint64{++layeredWrites;return bytes.size();};
    QObject::connect(layered,&UsbSerialWorker::helloReceived,[&](const QString& port,const usbv2::Hello& item){manager.onHello(port,item);});
    QObject::connect(layered,&UsbSerialWorker::closed,[&](const QString& port){manager.invalidatePortSession(port,"fake close");});
    const auto layeredHello=[&](const usbv2::Hello& item){
        std::array<std::uint8_t,usbv2::kControlMaxSize> wire{};std::size_t size=0;
        usbv2::encodeHello(item,wire,size);usbv2::Control message;usbv2::decodeControl(wire.data(),size,message);layered->handleControl(message);
    };
    layeredHello(h);T_CAN_TX_Request tx;tx.bus=0;tx.request_id=101;tx.can_id=0x123;tx.dlc=1;
    manager.sendTx(tx);spin(2);
    layered->controlBytesInWindow_=200;layered->admitIncomingControl(1);
    layered->controlBudgetViolated_=false;layered->controlByteTimes_.clear();layered->controlBytesInWindow_=0;layeredHello(h);
    check(manager.pendingTx_.size()==1&&layered->outstanding_.size()==1&&layeredWrites==1,"manager and worker both retain same-boot UNKNOWN credit");
    layered->controlBytesInWindow_=200;layered->admitIncomingControl(1);
    layered->controlBudgetViolated_=false;layered->controlByteTimes_.clear();layered->controlBytesInWindow_=0;
    ++h.bootEpoch;++h.sessionToken;layeredHello(h);
    check(manager.pendingTx_.isEmpty()&&layered->outstanding_.isEmpty(),"proven new boot releases both manager and worker physical contexts");
    tx.request_id=102;manager.sendTx(tx);spin(2);
    check(manager.pendingTx_.size()==1&&layered->outstanding_.size()==1&&layeredWrites==2,"new TX traverses both credit owners after new boot");
}
static void stress(int durationMs) {
    std::mt19937 rng(432509);usbv2::CanRxParser p(usbv2::Role::CanMulti);usbv2::CanRx out;
    std::array<std::uint8_t,24> wire{};std::uint64_t count=0;bool valid=true;
    QElapsedTimer time;time.start();
    do {
        auto f=frame(2,int(count&0xFFFF));f.raw.data[0]=std::uint8_t(count);
        usbv2::encodeCanRx(f,wire);int got=0;
        for(std::size_t offset=0;offset<wire.size();){auto n=std::min<std::size_t>(1+rng()%128,wire.size()-offset);
            for(std::size_t j=0;j<n;++j)got+=p.feed(wire[offset+j],std::uint32_t(time.elapsed()),out);offset+=n;}
        valid &= got==1 && out.sequence==f.sequence && out.raw.data==f.raw.data;
        ++count;
    }while(count<1000000 || time.elapsed()<durationMs);
    check(valid,"million-frame/random-chunk codec stress preserves payload/order/u16 rollover");
    std::cout<<"STRESS frames="<<count<<" elapsed_ms="<<time.elapsed()<<std::endl;
}
int main(int argc,char**argv){
    QCoreApplication app(argc,argv);
    if(app.arguments().contains("--stress-only")){stress(app.arguments().last().toInt());return failures?1:0;}
    codecTests();streamTests();managerTests(app);brokerTests();storageTests();audioTests();workerSerializationRate();workerRebootCredits();stress(10000);
    std::cout<<"AUDIT checks="<<checks<<" contract_failures="<<failures<<std::endl;
    return failures?1:0;
}
