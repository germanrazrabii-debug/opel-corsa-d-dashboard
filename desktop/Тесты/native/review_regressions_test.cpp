#include <QtCore>
#include <QtNetwork>
#include <QtSql>
#include <QSerialPort>
#include <array>
#include <thread>
#define private public
#include "diagnostics/elm327_server.h"
#undef private
#include "offline_fuel_fixture.h"
#include "storage/can_frame_logger.h"
#include "protocol/can_wire_codec.h"
#include <iostream>
#include <functional>

namespace {
bool check(bool value,const char* message){if(!value)std::cerr<<"FAIL: "<<message<<'\n';return value;}
bool spin(const std::function<bool()>& test,int ms=1500){QElapsedTimer t;t.start();while(!test()&&t.elapsed()<ms){QCoreApplication::processEvents();QThread::msleep(1);}return test();}
struct EventCounter:QObject {int calls=0;bool eventFilter(QObject*,QEvent* e)override{if(e->type()==QEvent::MetaCall)++calls;return false;}};

bool usbAndGuiQueues() {
    bool ok=true;OfflineFuelFixture f;
    // This is the actual worker decoder/emit path, before the bounded mailbox.
    auto* worker=f.manager.devices_.value("OFFLINE_A")->worker;
    worker->hasHello_=true;worker->hello_=f.manager.devices_.value("OFFLINE_A")->hello;
    usbv2::CanRx rx;rx.role=usbv2::Role::CanHigh;rx.bus=0;rx.sequence=++f.sequences[0];
    rx.raw.id=0x460;rx.raw.dlc=5;rx.raw.data={0xFF,0xC6,0x80,204,0};
    std::array<std::uint8_t,usbv2::kCanRxSize> wire{};usbv2::encodeCanRx(rx,wire);
    for(auto byte:wire)worker->ingestByte(byte,0);
    f.frame(0,0xC9,8,{0x80,0x29,0xD7,0,0xFF,0x50,0,0});
    f.frame(0,0x3E9,8,{0x19,0x48,0,0,0x19,0x3B,0,0});
    f.frame(0,0x4C1,8,{0,0,131});f.frame(0,0x361,7,{0x60,0,0,0,0x80});
    f.frame(2,0x305,6,{0,0,0x80});f.frame(2,0x230,7,{0,0,0x40});
    f.frame(2,0x260,3,{0x1F});f.frame(1,0x4E8,7,{0,0,0,0,0,0,4});
    QThread::msleep(1200);f.drain();
    ok &= check(!f.state.fuelAvailable() && !f.state.rpmAvailable() && !f.state.speedAvailable(),"worker-to-manager delay beyond original TTL cannot publish fresh fuel/RPM/speed");
    ok &= check(!f.state.indicators().contains("high_beam_enabled") && !f.state.indicators().contains("reverse_enabled"),"delayed stalk/reverse expire at original receipt");
    ok &= check(f.state.temperatureAvailable() && f.state.temperatureRemainingMs()<850,"coolant retains only original remaining TTL");
    ok &= check(f.state.indicatorRemainingMs("driver_door_open")<3850 && f.state.indicatorRemainingMs("driver_door_open")>3000
        && f.state.indicatorRemainingMs("hazard_enabled")<1850 && f.state.indicatorRemainingMs("position_lights_enabled")<3850,"body fields use original USB receipt");

    auto mailbox=f.manager.devices_.value("OFFLINE_A")->rx;
    const auto before=mailbox->stats();
    std::uint64_t last_capture=0;
    QObject::connect(&f.manager,&UsbDeviceManager::frameReceived,[&](const T_RAW_CAN_Frame& frame){if(frame.bus==0)last_capture=frame.timestamp_us;});
    f.hs(51);f.drain();const auto base_capture=last_capture;
    const auto load_before=mailbox->stats();
    std::thread producer([&]{
        usbv2::CanRx incoming;incoming.role=usbv2::Role::CanHigh;incoming.bus=0;incoming.deltaTimeMs=100;
        incoming.raw.id=0x460;incoming.raw.dlc=5;incoming.raw.data={0xFF,0xC6,0x80,102,0};
        for(int i=0;i<10000;++i){incoming.sequence=++f.sequences[0];emit worker->frameReceived("OFFLINE_A",incoming);}
    });producer.join();
    const auto queued=mailbox->stats();
    ok &= check(queued.size==UsbRxMailbox::CAPACITY && queued.high_water<=UsbRxMailbox::CAPACITY
        && queued.dropped_frames-load_before.dropped_frames==10000-UsbRxMailbox::CAPACITY
        && queued.wakeups-load_before.wakeups==1,"10k RX frames keep bounded queue and one pending notification with exact drop count");
    QCoreApplication::sendPostedEvents(&f.manager,QEvent::MetaCall);
    ok &= check(mailbox->stats().size==UsbRxMailbox::CAPACITY-UsbRxMailbox::DRAIN_LIMIT,"one drain has a bounded work budget");
    ok &= check(spin([&]{return mailbox->stats().size==0;}),"bounded mailbox drains under load");f.drain();
    ok &= check(last_capture-base_capture==10000ULL*100000ULL,"ESP delta capture timing includes dropped records");
    ok &= check(f.state.fuelAvailable() && f.state.fuelPercent()==40,"newest surviving fuel reaches state");
    ok &= check(mailbox->stats().frames>before.frames,"original RX statistics retained");
    f.hs(204);f.lose(true);f.hello(true,12);f.hs(51);f.drain();
    ok &= check(f.state.fuelAvailable() && f.state.fuelPercent()==20,"queued RX/close/new HELLO/new RX maintain session order");

    VehicleState state;VehicleStateBridge bridge(nullptr,&state);EventCounter counter;bridge.installEventFilter(&counter);
    V28CanUpdate u;u.rpm_updated=true;u.rpm_available=true;
    std::thread presenter([&]{for(int i=0;i<10000;++i){u.rpm=i%8000;u.rpm_received_at=std::chrono::steady_clock::now();bridge.enqueueCanUpdate(u);}});presenter.join();
    QCoreApplication::sendPostedEvents(&bridge,QEvent::MetaCall);
    ok &= check(counter.calls==1 && state.rpm()==1999,"10k presentation updates coalesce into one GUI event");
    bridge.enqueueCanUpdate(u);bridge.enqueueSourceInvalidation(1);
    QCoreApplication::sendPostedEvents(&bridge,QEvent::MetaCall);
    ok &= check(!state.rpmAvailable(),"pending GUI data cannot cross a reset");
    bridge.enqueueSourceInvalidation(1);bridge.enqueueSourceInvalidation(1);
    u.fuel_samples.insert(0,{60,true,std::chrono::steady_clock::now(),3});bridge.enqueueCanUpdate(u);
    QCoreApplication::sendPostedEvents(&bridge,QEvent::MetaCall);
    ok &= check(state.fuelAvailable() && state.fuelPercent()==60,"multiple coalesced resets preserve source generation");
    UsbRxMailbox controls;UsbRxMailbox::Record hello;hello.kind=UsbRxMailbox::Kind::Hello;
    for(std::size_t i=0;i<=UsbRxMailbox::CAPACITY;++i)controls.push(hello);
    ok &= check(controls.stats().size<=UsbRxMailbox::CAPACITY && controls.stats().dropped_controls>0
        && controls.take().front().kind==UsbRxMailbox::Kind::Closed,"control-only overflow is bounded and fails closed");
    return ok;
}

bool elmLifecycle() {
    bool ok=true;ELM327_Server elm;
    ok &= check(elm.start(QHostAddress::LocalHost,0),"ELM loopback starts");
    QTcpSocket peer;peer.connectToHost(QHostAddress::LocalHost,elm.server_port());
    ok &= check(spin([&]{return elm.client!=nullptr;}),"ELM loopback connects");
    if(!elm.client)return false;
    elm.process_obd("010C");const auto old=elm.next_token-1;elm.response_timeout();
    ok &= check(elm.active_tx_tokens.isEmpty(),"timeout cleans request tokens");
    elm.process_obd("010D");const auto current=elm.next_token-1;
    elm.accept_tx_rejection(old,"old");T_CAN_TX_Result result;result.status=CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
    elm.accept_tx_result(old,result);result.status=CorsaCanProtocol::TxStatus::SENT;elm.accept_tx_result(old,result);
    ok &= check(elm.request_active && elm.active_tx_tokens.contains(current),"old rejection/error/SENT result cannot terminate new request");
    elm.accept_tx_result(current,result);ok &= check(elm.request_active,"current SENT still awaits OBD response");
    elm.reset_settings();elm.process_obd("010C");elm.accept_tx_rejection(elm.next_token-1,"current");
    ok &= check(!elm.request_active && elm.active_tx_tokens.isEmpty() && !elm.timer->isActive(),"current rejection terminates and clears request");
    elm.process_obd("010C");result.status=CorsaCanProtocol::TxStatus::INTERNAL_ERROR;elm.accept_tx_result(elm.next_token-1,result);
    ok &= check(!elm.request_active && elm.active_tx_tokens.isEmpty(),"current error result terminates request");
    // Lifecycle deliberately left several asynchronous error prompts in flight.
    // A fresh TCP session gives AT assertions an unambiguous response boundary.
    peer.abort();
    ok &= check(spin([&]{return elm.client==nullptr;}),"old ELM session closes before AT smoke");
    peer.connectToHost(QHostAddress::LocalHost,elm.server_port());
    ok &= check(spin([&]{return elm.client!=nullptr&&peer.state()==QTcpSocket::ConnectedState;}),"fresh AT socket connects");
    QByteArray response;
    auto command=[&](QByteArray bytes){response.clear();peer.write(bytes+'\r');peer.flush();return spin([&]{response+=peer.readAll();return response.endsWith('>');});};
    ok &= check(command("ATE0") && response=="ATE0\rOK\r>","CarScanner-style echo init exact response");
    ok &= check(command("ATRV") && response=="?\r>","ATRV exact unsupported response");
    ok &= check(command("ATSP6") && response=="OK\r>","unsupported voltage does not break CAN protocol init");
    bool requested=false;QObject::connect(&elm,&ELM327_Server::can_tx_requested,[&](quint64,std::uint8_t,std::uint8_t,std::uint32_t,const QByteArray&,std::uint8_t){requested=true;});
    peer.write("010C\r");peer.flush();ok &= check(spin([&]{return requested;}),"OBD still reaches the local TX seam");
    T_RAW_CAN_Frame reply;reply.can_id=0x7E8;reply.dlc=8;reply.data={4,0x41,0x0C,0x1A,0xF8};reply.received_at=std::chrono::steady_clock::now();elm.accept_frame(reply);
    ok &= check(spin([&]{response+=peer.readAll();return response.contains("41 0C 1A F8");}),"OBD response formats after unsupported ATRV");
    elm.send_line(QByteArray(1000000,'X'));
    ok &= check(elm.client->bytesToWrite()>0,"shutdown regression actually has socket backlog");
    elm.stop();ok &= check(elm.client==nullptr,"stop releases client ownership immediately");
    QElapsedTimer time;time.start();while(time.elapsed()<100){QCoreApplication::processEvents();peer.readAll();QThread::msleep(1);}
    ok &= check(!elm.request_active && elm.active_tx_tokens.isEmpty(),"late socket flush/disconnect survives with clean request state");
    return ok;
}

bool storageWrap(bool usb,bool drop) {
    QTemporaryDir temporary;BOUNDED_Ring<T_STORED_CAN_Frame> ring(drop?2:4);
    CAN_Stream_Service stream(&ring);CAN_Frame_Logger logger(&ring);
    QObject::connect(&stream,&CAN_Stream_Service::epoch_started,&logger,&CAN_Frame_Logger::register_epoch);
    const auto path=temporary.filePath("wrap.sqlite");logger.start(path,"review");
    T_RAW_CAN_Frame frame;frame.bus=0;frame.can_id=0x123;frame.dlc=1;
    auto submit=[&](quint32 sequence){frame.sequence=sequence;++frame.timestamp_us;
        if(usb)stream.accept_usb_frame(frame);else {T_Packet p;p.id=TelemetryIds::RAW_CAN_FRAME;CAN_WIRE::encode_raw_frame(frame,p.value);stream.accept_packet(T_CLIENT::CAN,p);}};
    submit(drop?65530U:(usb?65534U:0xFFFFFFFEU));QMetaObject::invokeMethod(&logger,"drain",Qt::DirectConnection);
    if(drop)for(quint32 n:{65531U,65532U,65533U,65534U,65535U,0U,1U})submit(n);else submit(1);
    logger.stop();const auto connection=QUuid::createUuid().toString();auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);bool ok=db.open();
    QSqlQuery query(db);ok &= query.exec("SELECT sequence,missed_before FROM can_frames ORDER BY record_id");
    QVector<quint64> misses,sequences;while(query.next()){sequences.append(query.value(0).toULongLong());misses.append(query.value(1).toULongLong());}
    ok &= drop ? misses==QVector<quint64>{0,5,0} : misses==QVector<quint64>{0,2};
    ok &= sequences.size() && sequences.last()==1;
    query.finish();query=QSqlQuery();db.close();db=QSqlDatabase();QSqlDatabase::removeDatabase(connection);
    return check(ok,drop?"USB16 wrap plus bounded ring loss persists exact gap":"USB16/legacy32 sequence wrap persists exact gap");
}
}
int main(int argc,char** argv){QCoreApplication app(argc,argv);bool ok=usbAndGuiQueues();ok &= elmLifecycle();ok &= storageWrap(true,false);ok &= storageWrap(true,true);ok &= storageWrap(false,false);std::cout<<(ok?"Full-review regressions PASS\n":"Full-review regressions FAIL\n");return ok?0:1;}
