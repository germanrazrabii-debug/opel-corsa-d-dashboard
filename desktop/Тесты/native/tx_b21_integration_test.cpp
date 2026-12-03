#include <QtCore>
#include <QtNetwork>
#include <QtSql>
#include <QSerialPort>
#include <array>
#include <mutex>
#include <deque>
#define private public
#include "usb/usb_device_manager.h"
#include "diagnostics/gvret_server.h"
#include "diagnostics/elm327_server.h"
#include "storage/can_frame_logger.h"
#include "util/coalesced_diagnostics.h"
#undef private
#include "protocol/can_wire_codec.h"
#include <iostream>
#include <functional>

namespace {
bool check(bool ok,const char* why){if(!ok)std::cerr<<"FAIL: "<<why<<'\n';return ok;}
bool spin(const std::function<bool()>& test,int limit=1200){QElapsedTimer t;t.start();while(!test()&&t.elapsed()<limit){QCoreApplication::processEvents();QThread::msleep(1);}return test();}
void events(){for(int i=0;i<8;++i)QCoreApplication::processEvents();}
void u32(QByteArray& b,quint32 n){for(int i=0;i<4;++i)b.append(char(n>>(8*i)));}
void u64(QByteArray& b,quint64 n){for(int i=0;i<8;++i)b.append(char(n>>(8*i)));}
QByteArray envelope(const QByteArray& b){QByteArray w=QByteArray::fromHex("F1E0");w.append(char(b.size()));w.append(char(b.size()>>8));return w+b;}
bool negotiate(QTcpSocket& socket){
    if(!spin([&]{return socket.state()==QAbstractSocket::ConnectedState;}))return check(false,"client TCP connect deadline");
    socket.write(QByteArray::fromHex("F1E1"));socket.flush();
    if(!spin([&]{return socket.bytesAvailable()>=21;}))return check(false,"probe response deadline");
    const auto support=socket.read(21);if(support.left(9)!=QByteArray::fromHex("F1E143545831010700"))return check(false,"probe magic/version/features");
    socket.write(envelope(QByteArray::fromHex("0143545831")+support.mid(9,8)));socket.flush();
    if(!spin([&]{return socket.bytesAvailable()>=15;}))return check(false,"opt-in ack deadline");
    return check(socket.readAll().startsWith(QByteArray::fromHex("F1E00B008101")),"opt-in ack magic");
}
QByteArray tx(quint64 nonce,quint64 id,quint8 bus=2,quint8 flags=0,quint32 canId=0x255,QByteArray data=QByteArray::fromHex("04AEBB1122000000"),quint8 dlc=8){QByteArray b;b.append(char(2));u64(b,nonce);u64(b,id);b.append(char(bus));b.append(char(flags));u32(b,canId);b.append(char(dlc));b+=data;return envelope(b);}
usbv2::Hello hello(bool a,bool sw=true){usbv2::Hello h;h.role=a?usbv2::Role::CanHigh:usbv2::Role::CanMulti;h.hardwareId=a?44785001633520ULL:84461904674736ULL;h.bootEpoch=10;h.sessionToken=20;h.capabilities=a?0x10F:sw?0x60F:0x20F;h.availableBusMask=a?1:6;h.busCount=a?1:2;if(a)h.buses[0]={0,500000};else {h.buses[0]={1,95238};h.buses[1]={2,33333};}return h;}
void control(UsbSerialWorker* worker,usbv2::Control c){std::array<std::uint8_t,usbv2::kControlMaxSize> w{};std::size_t size=0;usbv2::encodeControl(c,w,size);for(std::size_t i=0;i<size;++i)worker->ingestByte(w[i],0);}
void result(UsbSerialWorker* worker,quint32 id,quint8 bus,quint32 canId,quint8 code,quint8 buffer=0xFF){usbv2::Control c;c.role=bus==0?usbv2::Role::CanHigh:usbv2::Role::CanMulti;c.bus=bus;c.type=usbv2::Type::TxResult;c.payloadLength=20;for(int i=0;i<4;++i){c.payload[i]=id>>(8*i);c.payload[8+i]=canId>>(8*i);}c.payload[4]=code;c.payload[5]=buffer;control(worker,c);events();}
struct Rig {
    UsbDeviceManager manager;CAN_TX_Broker broker;QVector<DiagnosticTxEvent> audit;QByteArray bytesA,bytesB;
    Rig(){
        for(bool a:{true,false}){auto port=a?QString("MOCK_A"):QString("MOCK_B");auto* d=new UsbDeviceManager::Device;d->thread=new QThread;d->worker=new UsbSerialWorker(port);manager.devices_.insert(port,d);manager.attachRx(d,port);
            auto* w=d->worker;w->activeBaud_=1000000;w->clock_.start();w->writable_=[]{return true;};w->writer_=[this,a](const QByteArray& bytes){(a?bytesA:bytesB)+=bytes;return bytes.size();};
            const auto h=hello(a);std::array<std::uint8_t,usbv2::kControlMaxSize> wire{};std::size_t n=0;usbv2::encodeHello(h,wire,n);for(std::size_t i=0;i<n;++i)w->ingestByte(wire[i],0);
        }
        QObject::connect(&broker,&CAN_TX_Broker::request_ready,&manager,&UsbDeviceManager::sendTx);
        broker.set_dispatch_admission([this](quint8 bus){return manager.txAdmissionDelayMs(bus);});
        QObject::connect(&manager,&UsbDeviceManager::txCapabilitiesChanged,&broker,&CAN_TX_Broker::set_tx_mask);
        QObject::connect(&manager,&UsbDeviceManager::sessionInvalidated,&broker,&CAN_TX_Broker::invalidate_buses);
        QObject::connect(&manager,&UsbDeviceManager::txResultReceived,&broker,&CAN_TX_Broker::accept_result);
        QObject::connect(&manager,&UsbDeviceManager::txCreditReleased,&broker,&CAN_TX_Broker::release_wire_credit);
        QObject::connect(&broker,&CAN_TX_Broker::tx_event,[this](const auto& e){audit.append(e);});events();
    }
    UsbSerialWorker* worker(bool a=false){return manager.devices_.value(a?"MOCK_A":"MOCK_B")->worker;}
    void advance(){
        for(auto& t:broker.request_times)t.clear();for(auto& t:manager.deviceTxTimes_)t.clear();
        // This fixture advances admitted producer windows, including the final
        // serialization boundary; dedicated pacing tests use real time instead.
        for(auto* d:manager.devices_)for(auto& at:d->worker->txWriteTimesNs_)at-=1000000000LL;
    }
    bool send(quint64 token,int bus=2,quint32 id=0x255){return broker.submit(DiagnosticSource::Gvret,token,bus,0,id,QByteArray::fromHex("0120000000000000"),8,1,token);}
};
bool codecs(){
    bool ok=true;for(bool a:{true,false})for(int bus=0;bus<3;++bus){auto h=hello(a);usbv2::TxRequest r;r.correlation=1;r.bootEpoch=h.bootEpoch;r.sessionToken=h.sessionToken;r.bus=bus;
        for(auto flags:{0,1,2,3}){r.raw.flags=flags;r.raw.id=(flags&1)?0x1ABCDE:0x255;r.raw.dlc=8;r.raw.data.fill(0);std::array<std::uint8_t,usbv2::kControlMaxSize> wire{};std::size_t size=0;
            ok &= check(usbv2::encodeTxRequest(r,h,wire,size)==(a?bus==0:bus>0),"capability-based canonical standard/ext/RTR authorization");}
    }
    auto old=hello(false,false);usbv2::TxRequest r;r.correlation=1;r.bus=2;r.bootEpoch=old.bootEpoch;r.sessionToken=old.sessionToken;r.raw.id=0x255;
    ok &= check(!usbv2::txAuthorized(r,old),"old B020F does not gain SW TX");
    T_CAN_TX_Result sw;sw.request_id=1;sw.bus=2;sw.can_id=0x255;sw.status=CorsaCanProtocol::TxStatus::SENT;sw.tx_buffer=0xFF;
    std::vector<std::uint8_t> legacy;T_CAN_TX_Result decoded;
    ok &= check(CAN_WIRE::encode_tx_result(sw,legacy)&&CAN_WIRE::decode_tx_result(legacy,decoded)&&decoded.bus==2&&decoded.tx_buffer==0xFF,"app-owned legacy adapter accepts SW terminal buffer FF without changing shared headers");
    return ok;
}
bool outcomesAndCredits(){
    Rig r;bool ok=true;
    r.send(100);events();auto guarded=r.manager.pendingTx_.cbegin().key();
    result(r.worker(),guarded,1,0x255,0,0);
    ok &= check(r.manager.pendingTx_.contains(guarded),"wrong wire bus cannot complete a pending request");
    usbv2::Control diagnostic;diagnostic.type=usbv2::Type::Error;diagnostic.role=usbv2::Role::CanMulti;diagnostic.bus=2;diagnostic.payloadLength=20;diagnostic.payload[0]=0x80;
    for(int i=0;i<4;++i)diagnostic.payload[4+i]=guarded>>(8*i);control(r.worker(),diagnostic);events();
    ok &= check(r.manager.pendingTx_.contains(guarded),"ERROR80 device diagnostic ID is not a TX correlation");
    result(r.worker(),guarded,2,0x255,0);
    for(int code=0;code<=8;++code){r.advance();const int at=r.audit.size();ok &= r.send(code+1);events();
        if(r.audit.size()<=at)return check(false,"submission event missing");const auto id=r.audit[at].tx.request.request_id;
        result(r.worker(),id,2,0x255,code);
        const auto end=r.audit.last();ok &= check(end.phase==1&&end.result.raw_usb_code==code&&end.result.outcome==AppTx::usbOutcome(code),"raw USB result table maps explicitly, including unknown code");
        if(code==7)ok &= check(end.result.status!=CorsaCanProtocol::TxStatus::NO_FREE_TX_BUFFER,"wire7 cannot alias legacy retryable buffer status");
    }
    // A+B each have seven, while B1+B2 share seven.
    Rig rate;for(int i=0;i<7;++i)ok &= rate.send(i,0,0x123);for(int i=0;i<7;++i)ok &= rate.send(100+i,i%2?1:2,0x456);
    ok &= check(!rate.send(200,2)&&!rate.send(201,0),"7 requests per device, not globally and not 7 per B bus");events();
    ok &= check(spin([&]{return rate.bytesA.size()==7*42&&rate.bytesB.size()==7*42;}),"independent board rates reach both mock writers");
    Rig credit;for(int i=0;i<64;++i){credit.advance();ok &= credit.send(i);events();}
    ok &= check(credit.manager.pendingTx_.size()==64,"64 wire credits reserved on B");
    for(auto it=credit.manager.pendingTx_.begin();it!=credit.manager.pendingTx_.end();++it)it->createdAtMs=-30001;
    credit.manager.expirePendingTx();events();
    ok &= check(credit.manager.pendingTx_.size()==64&&credit.broker.pending.isEmpty(),"client timeout resolves UNKNOWN but retains physical wire credits");
    ok &= check(credit.manager.txAdmissionDelayMs(1)==10&&credit.manager.txAdmissionDelayMs(2)==10
        &&credit.manager.pendingTx_.size()==64,"dispatch query preserves all64 UNKNOWN credits shared by B1/B2");
    credit.advance();credit.send(900);events();ok &= check(credit.bytesB.size()==64*42,"host timeout cannot create another firmware credit window");
    const auto id=credit.manager.pendingTx_.cbegin().key();result(credit.worker(),id,2,0x255,0);
    ok &= check(credit.manager.pendingTx_.size()==63&&credit.audit.last().phase==2,"late RESULT releases credit and records late evidence only");
    credit.advance();credit.send(901);events();ok &= check(credit.bytesB.size()==65*42,"one confirmed result releases exactly one credit");
    const int written=credit.bytesB.size();credit.manager.invalidatePortSession("MOCK_B","link_loss");
    ok &= check(credit.manager.pendingTx_.size()==64,"link loss preserves unresolved physical credits");
    credit.manager.onHello("MOCK_B",hello(false));events();
    ok &= check(credit.manager.pendingTx_.size()==64&&credit.bytesB.size()==written,"same-boot HELLO restores tracking without freeing credits or replaying UART");
    auto fresh=hello(false);fresh.bootEpoch++;fresh.sessionToken++;credit.manager.onHello("MOCK_B",fresh);events();
    ok &= check(credit.manager.pendingTx_.isEmpty()&&credit.bytesB.size()==written,"proven new boot/session releases old UNKNOWN credits without replay");
    return ok;
}
struct OfflineSerialPort final:QSerialPort {
    explicit OfflineSerialPort(QObject* parent):QSerialPort(parent){}
    bool open(OpenMode mode)override{setOpenMode(mode);return true;}
    void close()override{setOpenMode(NotOpen);}
};
bool partialWriteOwnership(){
    bool ok=true;
    for(int scenario=0;scenario<3;++scenario){
        Rig r;auto* worker=r.worker();delete worker->serial_;worker->serial_=new OfflineSerialPort(worker);
        worker->writable_=[worker]{return worker->serial_->isOpen();};
        const auto authorize=[&](usbv2::Hello h){
            if(!worker->openRuntimePort())return false;
            std::array<std::uint8_t,usbv2::kControlMaxSize> wire{};std::size_t size=0;
            if(!usbv2::encodeHello(h,wire,size))return false;
            for(std::size_t i=0;i<size;++i)worker->ingestByte(wire[i],0);
            events();return worker->hasHello_&&r.manager.devices_.value("MOCK_B")->hasHello;
        };
        ok &= check(authorize(hello(false)),"offline serial HELLO authorizes complete worker/manager chain");
        int writes=0,primary=0,released=0;
        QObject::connect(&r.broker,&CAN_TX_Broker::tx_result,[&](auto,auto,const auto&){++primary;});
        QObject::connect(&r.manager,&UsbDeviceManager::txCreditReleased,[&](quint32){++released;});
        worker->writer_=[&](const QByteArray&)->qint64{++writes;return scenario<2&&writes==1?2:-1;};
        ok &= check(r.send(1001),"partial-write fixture admitted once");
        ok &= check(spin([&]{return !worker->hasHello_&&primary==1;}),"write failure reaches manager and broker through bounded mailbox");
        if(r.audit.isEmpty())return check(false,"write failure retains audit evidence");
        const auto id=r.audit.first().tx.request.request_id;
        const auto terminal=r.audit.last();
        const int expected=scenario<2?1:0;
        std::cout<<"RC01 scenario="<<scenario<<" worker="<<worker->outstanding_.size()
            <<" manager="<<r.manager.pendingTx_.size()<<" broker="<<r.broker.wire_contexts.size()
            <<" outcome="<<int(terminal.result.outcome)<<" held="<<terminal.result.wire_credit_held
            <<" writes="<<writes<<std::endl;
        ok &= check(worker->outstanding_.size()==expected&&r.manager.pendingTx_.size()==expected
            &&r.broker.wire_contexts.size()==expected,"partial UNKNOWN holds 1/1/1; zero-byte NotSent releases 0/0/0");
        ok &= check(terminal.phase==1&&terminal.result.outcome==(scenario<2?AppTx::Outcome::Unknown:AppTx::Outcome::NotSent)
            &&terminal.result.wire_credit_held==(scenario<2)&&released==(scenario<2?0:1),"terminal outcome and physical-release signal agree");
        if(scenario==2)continue;
        const int before=writes;ok &= check(authorize(hello(false)),"same-boot reconnect authorizes without reopening a real COM");
        ok &= check(worker->outstanding_.size()==1&&r.manager.pendingTx_.size()==1
            &&r.broker.wire_contexts.size()==1&&writes==before,"same-boot UNKNOWN remains 1/1/1 without replay");
        if(scenario==0){
            result(worker,id,2,0x255,0);const int auditSize=r.audit.size();
            const auto late=r.audit.last();
            ok &= check(worker->outstanding_.isEmpty()&&r.manager.pendingTx_.isEmpty()&&r.broker.wire_contexts.isEmpty()
                &&released==1&&primary==1,"matching late terminal releases all owners exactly once without a second primary result");
            ok &= check(late.phase==2&&late.tx.source==DiagnosticSource::Gvret&&late.tx.token==1001
                &&late.tx.client_generation==1&&late.tx.client_request_id==1001&&late.result.raw_usb_code==0
                &&late.result.outcome==AppTx::Outcome::Sent,"late partial-write terminal retains phase2 correlated SENT evidence");
            result(worker,id,2,0x255,0);
            ok &= check(r.audit.size()==auditSize&&released==1&&writes==before,"duplicate late terminal causes no extra release/evidence or UART replay");
            std::cout<<"RC01_LATE worker="<<worker->outstanding_.size()<<" manager="<<r.manager.pendingTx_.size()
                <<" broker="<<r.broker.wire_contexts.size()<<" phase="<<int(late.phase)<<" releases="<<released<<std::endl;
        }else{
            auto next=hello(false);++next.bootEpoch;++next.sessionToken;
            ok &= check(authorize(next),"proven new boot HELLO reaches all owners");
            ok &= check(worker->outstanding_.isEmpty()&&r.manager.pendingTx_.isEmpty()&&r.broker.wire_contexts.isEmpty()
                &&released==1&&primary==1&&writes==before,"new boot frees old partial UNKNOWN exactly once without replay");
            worker->writer_=[&](const QByteArray& bytes)->qint64{++writes;return bytes.size();};
            ok &= r.send(1002);ok &= spin([&]{return writes==before+1;});
            ok &= check(worker->outstanding_.size()==1&&r.manager.pendingTx_.size()==1&&r.broker.wire_contexts.size()==1,
                "a new explicitly submitted TX obtains one credit after proven new boot");
        }
    }
    return ok;
}
bool extensionAndLiteral(){
    Rig r;GVRET_Server server;bool ok=server.start(QHostAddress::LocalHost,0);server.set_tx_mask(7);
    if(qEnvironmentVariableIsSet("CORSA_TX_TEST_TRACE")){server.set_debug(true);QObject::connect(&server,&GVRET_Server::event_log,[](const QString& text){std::cerr<<text.toStdString()<<'\n';});}
    QObject::connect(&server,&GVRET_Server::correlated_tx_requested,&r.broker,[&](quint64 token,quint64 gen,quint64 id,quint8 bus,quint8 flags,quint32 canId,const QByteArray& bytes,quint8 dlc){r.broker.submit(DiagnosticSource::Gvret,token,bus,flags,canId,bytes,dlc,gen,id);});
    QObject::connect(&r.broker,&CAN_TX_Broker::tx_event,&server,&GVRET_Server::accept_tx_event);
    QObject::connect(&server,&GVRET_Server::client_session_closed,&r.broker,[&](quint64 gen){r.broker.cancel_client(DiagnosticSource::Gvret,gen);});
    QTcpSocket peer;peer.connectToHost(QHostAddress::LocalHost,server.server_port());ok &= spin([&]{return server.client!=nullptr;});
    ok &= check(negotiate(peer),"safe discovery followed by nonce-bound opt-in handshake");
    const auto packet=tx(server.generation_,1);peer.write(packet.left(3));peer.flush();events();ok &= check(r.bytesB.isEmpty(),"fragmented extension header cannot submit early");
    peer.write(packet.mid(3));peer.flush();ok &= spin([&]{return r.bytesB.size()==42;});
    usbv2::Control wire;ok &= check(usbv2::decodeControl(reinterpret_cast<const std::uint8_t*>(r.bytesB.data()),42,wire),"mock UART contains a real USB42 request");
    ok &= check(QByteArray(reinterpret_cast<const char*>(wire.payload.data()+26),8)==QByteArray::fromHex("04AEBB1122000000"),"IPC0x255 payload is literal without inserted PCI/OBD");
    const quint32 request=quint8(wire.payload[0])|(quint32(wire.payload[1])<<8)|(quint32(wire.payload[2])<<16)|(quint32(wire.payload[3])<<24);
    result(r.worker(),request,2,0x255,7);ok &= spin([&]{return server.cache_.value(1).terminal;});
    const auto terminal=server.cache_.value(1).response;ok &= check(quint8(terminal[4+14])==3&&quint8(terminal[4+15])==7,"enhanced UNKNOWN carries raw7");
    ok &= spin([&]{return peer.peek(peer.bytesAvailable()).contains(terminal);});peer.readAll();peer.write(packet);peer.flush();
    ok &= spin([&]{return peer.peek(peer.bytesAvailable()).contains(terminal);});ok &= check(peer.readAll().contains(terminal)&&r.bytesB.size()==42,"duplicate ID replays cached status, never CAN");
    r.advance();peer.write(tx(server.generation_,2,2,0,0x255,QByteArray::fromHex("0120000000000000")));peer.flush();ok &= spin([&]{return r.bytesB.size()==84;});
    ok &= check(r.bytesB.mid(42+4+26,8)==QByteArray::fromHex("0120000000000000"),"Return payload stays literal");
    // A result must not be delivered to the next connection.
    const auto oldId=r.manager.pendingTx_.cbegin().key();const auto oldGeneration=server.generation_;peer.abort();ok &= spin([&]{return server.client==nullptr;});
    QTcpSocket next;next.connectToHost(QHostAddress::LocalHost,server.server_port());ok &= spin([&]{return server.client!=nullptr;});
    ok &= negotiate(next);next.readAll();
    result(r.worker(),oldId,2,0x255,0);events();ok &= check(server.generation_!=oldGeneration&&next.bytesAvailable()==0,"late old-client result does not leak to new peer");
    // Strict plain channel/DLC parsing must not mask bus4 into bus0.
    next.write(QByteArray::fromHex("F100550200000408000000000000000000"));next.flush();ok &= spin([&]{return server.client==nullptr;});
    ok &= check(r.bytesA.isEmpty()&&r.bytesB.size()==84,"malformed plain bus cannot alias another channel");server.stop();return ok;
}
bool writeAndHealth(){
    Rig r;bool ok=true;auto* w=r.worker();int failures=0;bool may=false;
    QObject::connect(w,&UsbSerialWorker::txWriteFailed,[&](quint32,const QString&,bool value){++failures;may=value;});
    int calls=0;w->writer_=[&](const QByteArray&)->qint64{return ++calls==1?2:-1;};r.send(1);events();w->flushWrites();w->flushWrites();w->flushWrites();events();
    ok &= check(failures==1&&may&&r.audit.last().result.outcome==AppTx::Outcome::Unknown,"partial write failure is UNKNOWN and is not retried as another command");
    Rig h;auto* hw=h.worker();usbv2::Control health;health.type=usbv2::Type::Health;health.role=usbv2::Role::CanMulti;health.bus=2;health.payloadLength=84;health.payload[0]=2;health.payload[1]=5;control(hw,health);events();
    ok &= check(h.manager.devices_.value("MOCK_B")->health.value(2).stateFlags==5,"bus2 HEALTH reaches host metrics");
    health.payload[1]=0;control(hw,health);events();h.send(1);events();ok &= check(h.bytesB.size()==42,"unhealthy snapshot does not arm/block explicit user TX");
    Rig zero;zero.worker()->writer_=[](const QByteArray&)->qint64{return 0;};zero.send(1);events();
    zero.worker()->flushWrites();zero.worker()->flushWrites();zero.worker()->flushWrites();events();
    ok &= check(zero.audit.last().result.outcome==AppTx::Outcome::NotSent&&zero.manager.pendingTx_.isEmpty(),"zero-progress write refusal is NOT_SENT and releases its credit");
    UsbSerialWorker burst("MOCK_BURST");burst.clock_.start();burst.hasHello_=true;burst.hello_=hello(false);int results=0;
    QObject::connect(&burst,&UsbSerialWorker::txResultReceived,[&](auto,auto){++results;});
    for(int n=1;n<=8;++n){usbv2::TxRequest request;request.correlation=n;request.bus=2;request.raw.id=0x255;request.bootEpoch=10;request.sessionToken=20;burst.outstanding_.insert(n,request);result(&burst,n,2,0x255,7);}
    ok &= check(results==8&&burst.hasHello_&&!burst.controlBudgetViolated_&&burst.controlByteTimes_.size()<=7,"valid bus2 result burst preserves RX/session with bounded arrival accounting");
    return ok;
}
bool sqlAudit(){
    QTemporaryDir dir;BOUNDED_Ring<T_STORED_CAN_Frame> ring(4);CAN_Frame_Logger logger(&ring);logger.start(dir.filePath("tx.sqlite"),"tx");Rig r;
    logger.tx_notification_=true; // Hold this consumer while normal network events continue.
    QObject::connect(&r.broker,&CAN_TX_Broker::tx_event,&logger,&CAN_Frame_Logger::enqueue_tx_event,Qt::DirectConnection);
    bool ok=r.send(1);events();const auto id=r.manager.pendingTx_.cbegin().key();const auto admitted=r.audit.last().tx.created_ms;
    QThread::msleep(25);result(r.worker(),id,2,0x255,7);events();const auto terminalTime=r.audit.last().pc_ms;
    r.advance();r.send(2);events();const auto timeout=r.manager.pendingTx_.cbegin().key();r.manager.pendingTx_[timeout].createdAtMs=-30001;r.manager.expirePendingTx();events();result(r.worker(),timeout,2,0x255,0);events();
    r.broker.submit(DiagnosticSource::Gvret,3,3,0,0x255,QByteArray(),0,1,3);events();QThread::msleep(30);logger.stop();
    const auto name=QUuid::createUuid().toString();auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(dir.filePath("tx.sqlite"));ok &= db.open();QSqlQuery q(db);
    ok &= q.exec("SELECT COUNT(*) FROM can_tx_events WHERE bus=2 AND completed_pc_ms IS NOT NULL AND normalized_outcome=3");ok &= q.next()&&q.value(0).toInt()==2;
    ok &= q.exec("SELECT raw_usb_code,normalized_outcome,status FROM can_tx_events WHERE raw_usb_code=7");ok &= q.next()&&q.value(1).toInt()==3&&q.value(2).toInt()!=7;
    ok &= q.exec("SELECT COUNT(*) FROM can_tx_audit WHERE phase=2 AND raw_usb_code=0");ok &= q.next()&&q.value(0).toInt()==1;
    ok &= q.exec("SELECT COUNT(*) FROM can_tx_events WHERE completed_pc_ms IS NULL");ok &= q.next()&&q.value(0).toInt()==0;
    q.prepare("SELECT requested_pc_ms,completed_pc_ms FROM can_tx_events WHERE request_id=?");q.addBindValue(qulonglong(id));ok &= q.exec()&&q.next();
    ok &= q.value(0).toLongLong()==admitted&&q.value(1).toLongLong()==terminalTime&&terminalTime>admitted;
    q=QSqlQuery();db.close();db=QSqlDatabase();QSqlDatabase::removeDatabase(name);return check(ok,"SQL preserves raw7/UNKNOWN/local-reject/late evidence without dangling pending rows");
}
bool dynamicCapsAndBounds(){
    Rig r;GVRET_Server server;server.start(QHostAddress::LocalHost,0);
    if(qEnvironmentVariableIsSet("CORSA_TX_TEST_TRACE")){server.set_debug(true);QObject::connect(&server,&GVRET_Server::event_log,[](const QString& text){std::cerr<<text.toStdString()<<'\n';});}
    QObject::connect(&r.manager,&UsbDeviceManager::txCapabilitiesChanged,&server,&GVRET_Server::set_tx_mask);
    r.manager.invalidatePortSession("MOCK_A","test_before_HELLO");r.manager.invalidatePortSession("MOCK_B","test_before_HELLO");
    QTcpSocket c;c.connectToHost(QHostAddress::LocalHost,server.server_port());bool ok=spin([&]{return server.client!=nullptr;});ok &= negotiate(c);
    ok &= check(server.tx_mask_==0,"connection before HELLO has no invented TX capability");
    r.manager.onHello("MOCK_B",hello(false));events();ok &= check(server.tx_mask_==6,"B060F adds bus1/bus2 TX dynamically");
    auto old=hello(false,false);r.manager.onHello("MOCK_B",old);events();
    ok &= check(server.tx_mask_==2,"old B020F removes SW capability dynamically");
    r.manager.invalidatePortSession("MOCK_B","loss");events();ok &= check(server.tx_mask_==0,"disconnect removes authorized capabilities");
    // A bad private frame followed by an embedded plain TX must close the
    // connection without parsing the trailing bytes as a second command.
    int dispatches=0;QObject::connect(&server,&GVRET_Server::can_tx_requested,[&](auto,auto,auto,auto,auto,auto){++dispatches;});
    c.write(envelope(QByteArray::fromHex("02"))+QByteArray::fromHex("F100550200000208012000000000000000"));c.flush();
    ok &= spin([&]{return server.client==nullptr;});ok &= check(dispatches==0,"malformed E0 cannot expose embedded F1 00 as CAN TX");
    QTcpSocket next;next.connectToHost(QHostAddress::LocalHost,server.server_port());ok &= spin([&]{return server.client!=nullptr;});ok &= negotiate(next);
    next.write(QByteArray::fromHex("F100550200000208012000000000000000"));next.flush();ok &= spin([&]{return server.client==nullptr;});
    ok &= check(dispatches==0,"plain TX is disabled after explicit correlated opt-in");
    QObject receiver;auto log=std::make_shared<CoalescedDiagnostics>(&receiver);
    for(int n=0;n<100000;++n)log->submit(n%8,"bounded flood");
    ok &= check(log->posted_&&log->items_[0].count==12500,"diagnostic flood retains fixed counters and one main-thread wakeup");
    server.stop();return ok;
}
bool cacheAndRtr(){
    Rig r;GVRET_Server server;bool ok=server.start(QHostAddress::LocalHost,0);server.set_tx_mask(7);
    QObject::connect(&server,&GVRET_Server::correlated_tx_requested,&r.broker,[&](quint64 token,quint64 gen,quint64 id,quint8 bus,quint8 flags,quint32 canId,const QByteArray& bytes,quint8 dlc){r.broker.submit(DiagnosticSource::Gvret,token,bus,flags,canId,bytes,dlc,gen,id);});
    QObject::connect(&r.broker,&CAN_TX_Broker::tx_event,&server,&GVRET_Server::accept_tx_event);
    QTcpSocket peer;peer.connectToHost(QHostAddress::LocalHost,server.server_port());ok &= spin([&]{return server.client!=nullptr;});ok &= negotiate(peer);
    peer.write(tx(server.generation_,1,2,2,0x255,QByteArray(8,0),8));peer.flush();ok &= spin([&]{return r.bytesB.size()==42;});
    usbv2::Control parsed;ok &= usbv2::decodeControl(reinterpret_cast<const std::uint8_t*>(r.bytesB.data()),42,parsed);
    ok &= check(parsed.payload[24]==2&&parsed.payload[25]==8,"enhanced standard RTR preserves flags and DLC without a data payload");
    result(r.worker(),r.manager.pendingTx_.cbegin().key(),2,0x255,0);
    peer.write(tx(server.generation_,2,1,3,0x1ABCDE,QByteArray(8,0),8));peer.flush();ok &= spin([&]{return r.bytesB.size()==84;});
    ok &= usbv2::decodeControl(reinterpret_cast<const std::uint8_t*>(r.bytesB.data()+42),42,parsed);
    ok &= check(parsed.payload[24]==3&&QByteArray(reinterpret_cast<const char*>(parsed.payload.data()+20),4)==QByteArray::fromHex("DEBC1A00"),"enhanced extended RTR reaches the literal USB request");
    result(r.worker(),r.manager.pendingTx_.cbegin().key(),1,0x1ABCDE,0,0);
    T_RAW_CAN_Frame remote;remote.bus=2;remote.flags=2;remote.can_id=0x255;remote.dlc=8;remote.timestamp_us=7;
    server.accept_frame(remote);QByteArray body=QByteArray::fromHex("830202");u32(body,0x255);body.append(char(8));u64(body,7);body+=QByteArray(8,0);
    ok &= check(spin([&]{return peer.peek(peer.bytesAvailable()).contains(envelope(body));}),"opt-in RX RTR is explicit, not a fabricated plain data frame");peer.readAll();
    QByteArray flood;for(int id=3;id<=300;++id)flood+=tx(server.generation_,id);peer.write(flood);peer.flush();
    ok &= spin([&]{return server.highest_client_id_==300&&r.bytesB.size()==7*42;});
    ok &= check(server.cache_.size()<=256,"pending/terminal replay cache is bounded under hundreds of requests");
    int evicted=1;while(evicted<=300&&server.cache_.contains(evicted))++evicted;
    const auto written=r.bytesB.size();peer.readAll();peer.write(tx(server.generation_,evicted));peer.flush();
    ok &= spin([&]{return peer.peek(peer.bytesAvailable()).contains("expired_request_id");});
    ok &= check(r.bytesB.size()==written,"evicted older ID cannot submit CAN again");
    server.stop();return ok;
}
bool coldNonce(){
    quint64 oldNonce=0;bool ok=true;
    {GVRET_Server server;server.start(QHostAddress::LocalHost,0);QTcpSocket peer;peer.connectToHost(QHostAddress::LocalHost,server.server_port());
        ok &= spin([&]{return server.client!=nullptr;});ok &= negotiate(peer);oldNonce=server.generation_;server.stop();}
    GVRET_Server recreated;recreated.start(QHostAddress::LocalHost,0);QTcpSocket peer;peer.connectToHost(QHostAddress::LocalHost,recreated.server_port());
    ok &= spin([&]{return recreated.client!=nullptr;});ok &= negotiate(peer);int requests=0;
    QObject::connect(&recreated,&GVRET_Server::correlated_tx_requested,[&](auto,auto,auto,auto,auto,auto,auto,auto){++requests;});
    ok &= check(oldNonce&&oldNonce!=recreated.generation_,"cold server recreation issues a fresh nonzero random nonce");
    peer.write(tx(oldNonce,1));peer.flush();ok &= spin([&]{return recreated.client==nullptr;});
    ok &= check(requests==0,"an old queued TX packet cannot bind to a freshly negotiated connection");recreated.stop();return ok;
}
bool migrationV5(){
    QTemporaryDir dir;BOUNDED_Ring<T_STORED_CAN_Frame> ring(4);CAN_Frame_Logger logger(&ring);const auto path=dir.filePath("old5.sqlite");logger.start(path,"old");
    T_CAN_TX_Request request;request.request_id=11;request.bus=1;request.can_id=0x7DF;logger.register_tx_request(request,100);
    T_CAN_TX_Result before;before.request_id=11;before.bus=1;before.can_id=0x7DF;before.status=CorsaCanProtocol::TxStatus::SENT;before.tx_buffer=0;logger.register_tx_result(before,200);logger.stop();
    const auto name=QUuid::createUuid().toString();auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(path);bool ok=db.open();QSqlQuery q(db);
    ok &= q.exec("DROP TABLE can_tx_audit");
    for(const auto& column:{"source","client_generation","client_request_id","normalized_outcome","raw_usb_code","reason"})ok &= q.exec("ALTER TABLE can_tx_events DROP COLUMN "+QString(column));
    q.exec("SELECT sql FROM sqlite_master WHERE name='can_tx_validate_insert'");q.next();auto trigger=q.value(0).toString().replace("BETWEEN 0 AND 2","BETWEEN 0 AND 1");q.finish();
    ok &= q.exec("DROP TRIGGER can_tx_validate_insert");ok &= q.exec(trigger);ok &= q.exec("PRAGMA user_version=5");q.finish();
    logger.start(path,"new");ok &= check(logger.ready(),"schema5 TX history upgrades additively");
    DiagnosticTxEvent event;event.tx.source=DiagnosticSource::Gvret;event.tx.request=request;event.tx.request.request_id=12;event.tx.request.bus=2;
    event.tx.client_generation=0xFFFFFFFFFFFFFFFFULL;event.tx.client_request_id=0xFFFFFFFFFFFFFFFEULL;event.tx.created_ms=300;event.pc_ms=400;event.phase=1;
    event.result.app_outcome_valid=true;event.result.outcome=AppTx::Outcome::Unknown;event.result.raw_usb_code=7;event.result.reason="delivery_unknown";
    logger.enqueue_tx_event(event);logger.drain_tx_events();logger.stop();
    ok &= q.exec("SELECT completed_pc_ms,status,data FROM can_tx_events WHERE session_id='old'")&&q.next();ok &= q.value(0).toLongLong()==200&&q.value(1).toInt()==int(CorsaCanProtocol::TxStatus::SENT)&&q.value(2).toByteArray()==QByteArray(8,0);q.finish();
    ok &= q.exec("SELECT client_generation,client_request_id,raw_usb_code,normalized_outcome FROM can_tx_events WHERE session_id='new'")&&q.next();
    ok &= q.value(0).toString()=="18446744073709551615"&&q.value(1).toString()=="18446744073709551614"&&q.value(2).toInt()==7&&q.value(3).toInt()==3;
    q=QSqlQuery();db.close();db=QSqlDatabase();QSqlDatabase::removeDatabase(name);return check(ok,"schema6 keeps old TX rows and exact full-width correlations/raw7/UNKNOWN");
}
usbv2::Control resultControl(quint32 id,quint8 bus=2,quint32 canId=0x255){
    usbv2::Control c;c.type=usbv2::Type::TxResult;c.role=bus==0?usbv2::Role::CanHigh:usbv2::Role::CanMulti;c.bus=bus;c.payloadLength=20;
    for(int i=0;i<4;++i){c.payload[i]=id>>(8*i);c.payload[8+i]=canId>>(8*i);}c.payload[5]=bus==2?0xFF:0;return c;
}
bool reconnectBatchAndEvidence(){
    Rig r;bool ok=true;
    for(int n=1;n<=8;++n){r.advance();ok &= r.send(n);events();}
    auto* w=r.worker();const auto ids=r.manager.pendingTx_.keys();const auto bytes=r.bytesB.size();
    w->stop();events();w->activeBaud_=1000000; // Fake reopen; no COM open.
    std::array<std::uint8_t,usbv2::kControlMaxSize> wire{};std::size_t size=0;usbv2::encodeHello(hello(false),wire,size);
    // Exactly one arrival: do not drain manager/worker events between HELLO/results.
    for(std::size_t i=0;i<size;++i)w->ingestByte(wire[i],0);
    for(auto id:ids)control(w,resultControl(id));
    ok &= check(r.manager.pendingTx_.size()==8,"single arrival is queued before manager processing");events();
    int late=0;for(const auto& e:r.audit)late+=e.phase==2&&e.result.raw_usb_code==0;
    ok &= check(late==8&&r.manager.pendingTx_.isEmpty()&&w->outstanding_.isEmpty()&&r.broker.wire_contexts.isEmpty()&&r.bytesB.size()==bytes,"same-read HELLO+8 late results releases all credits with no phantom tracking or resend");
    QTemporaryDir dir;const auto path=dir.filePath("eviction.sqlite");BOUNDED_Ring<T_STORED_CAN_Frame> ring(4);CAN_Frame_Logger logger(&ring);logger.start(path,"eviction");logger.tx_notification_=true;
    const auto auditConnection=QObject::connect(&r.broker,&CAN_TX_Broker::tx_event,&logger,&CAN_Frame_Logger::enqueue_tx_event,Qt::DirectConnection);
    r.advance();r.send(100);events();const auto id=r.manager.pendingTx_.cbegin().key();
    r.manager.pendingTx_[id].createdAtMs=-30001;r.manager.expirePendingTx();events();
    logger.drain_tx_events();
    for(int n=0;n<600;++n){r.broker.submit(DiagnosticSource::Elm,n,3,0,0,QByteArray(),0,9,n);if(n%100==99)logger.drain_tx_events();}
    ok &= check(!r.broker.completed.contains(id)&&r.broker.wire_contexts.contains(id),"600 rejects cannot evict unresolved physical context");
    control(w,resultControl(id));events();const auto e=r.audit.last();
    ok &= check(e.phase==2&&e.tx.token==100&&e.tx.client_generation==1&&e.tx.client_request_id==100&&e.result.raw_usb_code==0&&r.broker.wire_contexts.isEmpty(),"late physical result retains exact source/client/request correlation after completed-cache eviction");
    QObject::disconnect(auditConnection);logger.stop();
    const auto connectionName=QUuid::createUuid().toString();auto db=QSqlDatabase::addDatabase("QSQLITE",connectionName);db.setDatabaseName(path);ok &= db.open();
    {QSqlQuery q(db);q.prepare("SELECT normalized_outcome FROM can_tx_events WHERE request_id=?");q.addBindValue(id);ok &= q.exec()&&q.next()&&q.value(0).toInt()==3;
        q.prepare("SELECT source,client_generation,client_request_id,raw_usb_code FROM can_tx_audit WHERE phase=2 AND request_id=?");q.addBindValue(id);
        ok &= check(q.exec()&&q.next()&&q.value(0).toInt()==1&&q.value(1).toString()=="1"&&q.value(2).toString()=="100"&&q.value(3).toInt()==0,"SQL retains UNKNOWN primary plus correlated late SENT evidence after600 rejects");}
    db.close();db=QSqlDatabase();QSqlDatabase::removeDatabase(connectionName);
    // Foreign/duplicate flood must not grow posted events or steal a real credit.
    r.advance();r.send(101);events();const auto real=r.manager.pendingTx_.cbegin().key();const auto rx=r.manager.devices_.value("MOCK_B")->rx;
    const auto wakes=rx->stats().wakeups;
    for(int n=0;n<5000;++n){control(w,resultControl(real+100000));control(w,resultControl(real,1));control(w,resultControl(real,2,0x254));auto foreign=resultControl(real);foreign.role=usbv2::Role::CanHigh;control(w,foreign);}
    ok &= check(rx->stats().size==0&&rx->stats().wakeups==wakes&&w->hasHello_&&r.manager.pendingTx_.contains(real),"unknown correlation/wrong bus/ID/role flood owns no credit and posts no manager events");
    for(int n=0;n<5000;++n)control(w,resultControl(real));
    ok &= check(rx->stats().size==1&&w->hasHello_,"duplicate flood coalesces to the original pending result");events();
    ok &= check(r.manager.pendingTx_.isEmpty()&&w->outstanding_.isEmpty(),"duplicates release exactly one real credit");
    Rig all;for(int n=0;n<64;++n){all.advance();ok &= all.send(n);events();}auto pending=all.manager.pendingTx_.keys();all.worker()->stop();events();all.worker()->activeBaud_=1000000;
    usbv2::encodeHello(hello(false),wire,size);for(std::size_t i=0;i<size;++i)all.worker()->ingestByte(wire[i],0);
    for(auto correlation:pending)control(all.worker(),resultControl(correlation));events();
    ok &= check(all.manager.pendingTx_.isEmpty()&&all.broker.wire_contexts.isEmpty()&&all.worker()->outstanding_.isEmpty(),"all64 late results survive one reconnect arrival within bounded mailbox");
    all.advance();all.send(999);events();all.manager.pendingTx_.begin()->createdAtMs=-30001;all.manager.expirePendingTx();auto next=hello(false);++next.bootEpoch;++next.sessionToken;all.manager.onHello("MOCK_B",next);events();
    ok &= check(all.broker.wire_contexts.isEmpty(),"proven new boot retires unresolved evidence metadata");
    return ok;
}
bool healthyAndLockedAuditStop(){
    bool ok=true;
    for(int count:{400,512}){
        QTemporaryDir dir;const auto path=dir.filePath("stop.sqlite");BOUNDED_Ring<T_STORED_CAN_Frame> ring(4);CAN_Frame_Logger logger(&ring);logger.start(path,"stop");logger.tx_notification_=true;
        for(int n=1;n<=count;++n){DiagnosticTxEvent e;e.phase=1;e.tx.request.request_id=n;e.tx.request.bus=2;e.tx.request.can_id=0x255;e.pc_ms=200;e.tx.created_ms=100;e.result.app_outcome_valid=true;e.result.outcome=AppTx::Outcome::Unknown;e.result.reason="healthy_stop";logger.enqueue_tx_event(e);}
        logger.stop();const auto name=QUuid::createUuid().toString();auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(path);ok &= db.open();
        {QSqlQuery q(db);ok &= q.exec("SELECT COUNT(*) FROM can_tx_audit")&&q.next()&&q.value(0).toInt()==count;ok &= q.exec("SELECT COUNT(*) FROM can_tx_events")&&q.next()&&q.value(0).toInt()==count;}
        db.close();db=QSqlDatabase();QSqlDatabase::removeDatabase(name);
    }
    QTemporaryDir dir;const auto path=dir.filePath("locked.sqlite");BOUNDED_Ring<T_STORED_CAN_Frame> ring(4);CAN_Frame_Logger logger(&ring);logger.start(path,"locked");logger.tx_notification_=true;
    DiagnosticTxEvent e;e.phase=1;e.tx.request.request_id=1;e.tx.request.bus=2;e.tx.request.can_id=0x255;logger.enqueue_tx_event(e);
    const auto name=QUuid::createUuid().toString();auto lock=QSqlDatabase::addDatabase("QSQLITE",name);lock.setDatabaseName(path);ok &= lock.open();
    bool explicitLoss=false;QObject::connect(&logger,&CAN_Frame_Logger::storage_error,[&](const QString& text){explicitLoss|=text.contains("shutdown dropped 1 events");});
    {QSqlQuery q(lock);ok &= q.exec("BEGIN IMMEDIATE");QElapsedTimer clock;clock.start();logger.stop();ok &= check(clock.elapsed()<8000&&explicitLoss&&logger.tx_events_.isEmpty(),"permanent SQLite lock produces a bounded explicit shutdown-loss outcome");q.exec("ROLLBACK");}
    lock.close();lock=QSqlDatabase();QSqlDatabase::removeDatabase(name);return check(ok,"healthy stop persists400/512 terminal audit and primary rows");
}
bool receiptAndElmBounds(){
    Rig r;r.send(1);events();const auto id=r.manager.pendingTx_.cbegin().key();const auto before=QDateTime::currentMSecsSinceEpoch();
    const auto mono=std::chrono::steady_clock::now();control(r.worker(),resultControl(id));const auto after=QDateTime::currentMSecsSinceEpoch();QThread::msleep(250);events();
    const auto terminal=r.audit.last();bool ok=check(terminal.phase==1&&terminal.pc_ms>=before&&terminal.pc_ms<=after
        &&terminal.result.host_received_at>=mono&&std::chrono::steady_clock::now()-terminal.result.host_received_at>=std::chrono::milliseconds(250),"terminal UTC/monotonic receipt survives250ms manager stall");
    ELM327_Server elm(2);ok &= elm.start(QHostAddress::LocalHost,0);QTcpSocket peer;peer.connectToHost(QHostAddress::LocalHost,elm.server_port());ok &= spin([&]{return elm.client!=nullptr;});
    int closed=0;QObject::connect(&elm,&ELM327_Server::client_session_closed,[&](quint64){++closed;});
    auto* old=elm.client;for(int n=0;n<10000&&elm.client;++n)elm.send_line(QByteArray(1024,'A'));
    ok &= check(!elm.client&&closed==1&&old->bytesToWrite()<=1024*1024&&elm.active_tx_tokens.isEmpty(),"ELM slow-reader output capped1MiB and cleaned once");events();
    QTcpSocket next;next.connectToHost(QHostAddress::LocalHost,elm.server_port());ok &= spin([&]{return elm.client!=nullptr;});const auto generation=elm.client_generation_;
    ok &= check(elm.client->readBufferSize()==4097,"ELM socket input capped before read");
    elm.input=QByteArray(100,'\r');elm.process_input(generation);
    ok &= check(elm.input.size()==68&&elm.parse_scheduled_,"ELM consumes at most32 commands per callback");events();
    next.readAll();next.write("ATI\r");next.flush();ok &= spin([&]{return next.peek(next.bytesAvailable()).contains("ELM327");});ok &= check(next.readAll().contains("ELM327"),"fresh ELM peer remains usable after slow-client cleanup");
    next.write(QByteArray(5000,'X'));next.flush();ok &= spin([&]{return elm.client==nullptr;});ok &= check(closed==2&&elm.input.isEmpty(),"oversized ELM input closes only its client and clears state");
    elm.stop();return ok;
}
bool actualElmCli(){
    const auto exe=QCoreApplication::applicationDirPath()+"/Corsa_Backend.exe";bool ok=true;
    for(const auto& bus:{QString("2"),QString("3"),QString("256")}){
        QProcess process;process.start(exe,{"--offline-smoke","--elm-bus",bus,"--no-gvret"});
        ok &= process.waitForStarted(1000)&&process.waitForFinished(3000);
        // No IPC credentials: valid config reaches the auth gate4, invalid stays2.
        ok &= check(process.exitCode()==(bus=="2"?4:2),"actual backend CLI admits bus2 and rejects bus3/256 before any external I/O");
    }
    QProcess help;help.start(exe,{"--help"});ok &= help.waitForStarted(1000)&&help.waitForFinished(3000);
    const auto text=help.readAllStandardOutput()+help.readAllStandardError();ok &= check(text.contains("0, 1 or 2"),"actual CLI help advertises all three buses");return ok;
}
}
int main(int argc,char** argv){QCoreApplication app(argc,argv);bool ok=true;
    auto run=[&](const char* name,const std::function<bool()>& test){const bool pass=test();std::cout<<name<<' '<<(pass?"PASS":"FAIL")<<std::endl;ok &=pass;};
    run("codecs",codecs);run("outcomes/credits",outcomesAndCredits);run("partial-write ownership",partialWriteOwnership);run("extension/literal",extensionAndLiteral);run("write/health",writeAndHealth);run("SQL audit",sqlAudit);run("dynamic/bounds",dynamicCapsAndBounds);
    run("cache/RTR",cacheAndRtr);run("cold nonce",coldNonce);
    run("schema5 migration",migrationV5);
    run("same-read reconnect/evidence",reconnectBatchAndEvidence);run("healthy/locked audit stop",healthyAndLockedAuditStop);
    run("receipt/ELM bounds",receiptAndElmBounds);run("actual ELM CLI",actualElmCli);
    std::cout<<(ok?"B2.1 full TX mock integration PASS\n":"B2.1 integration FAIL\n");return ok?0:1;}
