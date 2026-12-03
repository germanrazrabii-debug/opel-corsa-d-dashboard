#include <QtCore>
#include <QtNetwork>
#include <QtSql>
#include <QSerialPort>
#include <array>
#include <functional>
#define private public
#include "diagnostics/ipc_status_reader.h"
#include "final/vehicle_state_bridge.h"
#undef private
#include "offline_fuel_fixture.h"
#include "final/frontend_ipc.h"
#include <iostream>

namespace {
bool check(bool value,const char* why){if(!value)std::cerr<<"FAIL "<<why<<'\n';return value;}
void events(){for(int n=0;n<8;++n)QCoreApplication::processEvents();}
T_RAW_CAN_Frame frame(IpcRead::Clock::time_point at,int block=3){T_RAW_CAN_Frame f;f.bus=2;f.can_id=0x555;f.dlc=8;f.data[0]=block;f.received_at=at;return f;}
struct Fixture {
    CAN_TX_Broker broker;IpcStatusReader reader{&broker};IpcRead::Clock::time_point now=IpcRead::Clock::now();
    QVector<T_CAN_TX_Request> sent;QVector<DiagnosticTxEvent> audit;
    Fixture(){reader.now_=[this]{return now;};broker.set_tx_mask(6);reader.start();reader.authorize(4);reader.setCapabilities(4);reader.timer_.stop();
        QObject::connect(&broker,&CAN_TX_Broker::request_ready,[this](const auto& r){sent.append(r);});
        QObject::connect(&broker,&CAN_TX_Broker::tx_event,&reader,&IpcStatusReader::observeTx);
        QObject::connect(&broker,&CAN_TX_Broker::tx_event,[this](const auto& e){audit.append(e);});}
    void step(int ms=500){now+=std::chrono::milliseconds(ms);reader.step();reader.timer_.stop();events();}
    void identify(){step();auto f=frame(now);f.can_id=0x655;f.data={4,0x5A,0x9A,0x20,4,0,0,0};reader.acceptFrame(f);}
    QJsonObject values(){return IpcRead::json(reader.state_,now).value("fields").toObject();}
    void release(const T_CAN_TX_Request& request){T_CAN_TX_Result r;r.request_id=request.request_id;r.bus=2;r.can_id=0x255;r.app_outcome_valid=true;r.outcome=AppTx::Outcome::Sent;broker.accept_result(r,123);}
};
bool masks(){
    Fixture f;f.identify();bool ok=f.reader.state_.identified;
    const std::array<std::array<int,3>,25> expected={{{3,1,2},{3,1,4},{3,1,8},{3,1,16},{3,2,1},{3,2,8},{3,2,16},{3,2,64},{3,2,128},{3,4,2},{3,4,32},{3,5,4},{3,5,8},{3,5,16},{3,5,32},{3,5,128},{3,6,4},{3,6,128},{3,7,1},{3,7,8},{3,7,16},{3,7,32},{5,3,1},{5,6,1},{3,6,2}}};
    int n=0;for(const auto& field:IpcRead::fields()){
        if(!field.block)continue;
        ok &= check(expected[n++]==std::array<int,3>{field.block,field.byte,field.mask},"literal full-CAN indices/masks match owner table without extra offset");
        auto raw=frame(f.now,field.block);raw.data[field.byte]=field.mask;f.reader.acceptFrame(raw);
        auto item=f.values().value(field.name).toObject();ok &= check(item.value("active").isBool()&&item.value("active").toBool()==!field.inverted&&item.value("raw_bit").toBool(),"each single-bit field decodes, including inverted fluid OK separately");
        raw.data[field.byte]=0;f.reader.acceptFrame(raw);item=f.values().value(field.name).toObject();
        ok &= check(item.value("active").isBool()&&item.value("active").toBool()==field.inverted&&!item.value("raw_bit").toBool(),"fresh zero is known OFF (or inverted fluid OK)");
    }
    const auto values=f.values();for(const auto* name:{"eps_yellow","exterior_lighting"})ok &= check(values.value(name).toObject().value("active").isNull()&&values.value(name).toObject().value("mask").isNull(),"unmapped EPS/exterior remain unknown with no invented bits");
    auto raw=frame(f.now);raw.data[2]=0x80;f.reader.acceptFrame(raw);
    const auto esp=f.values().value("esp").toObject();ok &= check(esp.value("active").toBool()&&!esp.value("enabled").toBool()&&esp.value("mapping")=="source","disabled equipment retains source-derived ON, never coerced to OFF");
    for(const auto* name:{"glow_plug","water_in_fuel","cruise_control","esp","fog_front","park_pilot","trailer_turn","afl","eps_yellow","exterior_lighting"})ok &= check(!values.value(name).toObject().value("enabled").toBool(),"petrol/unconfirmed equipment default disabled");
    return ok;
}
bool identityAndFreshness(){
    Fixture f;bool ok=true;auto block=frame(f.now);block.data[5]=0x20;f.reader.acceptFrame(block);ok &= check(f.values().value("turn_left").toObject().value("active").isNull(),"no table applies before identity RX");
    f.step();auto id=frame(f.now);id.can_id=0x655;id.data={2,0xEE,1,0x20,4,0,0,0};f.reader.acceptFrame(id);ok &= check(!f.reader.state_.identified,"actuator reply is not identity");
    id.data={4,0x5A,0x9A,0x20,5,0,0,0};f.reader.acceptFrame(id);f.step();ok &= check(!f.reader.state_.identified&&f.sent.size()==1,"foreign IPC2005 cannot silently enable table or block reads");
    id.data[4]=4;f.reader.acceptFrame(id);ok &= check(!f.reader.state_.identified,"identity mismatch latched until fresh USB session");
    f.reader.invalidate(4);f.reader.authorize(4);f.identify();ok &= check(f.reader.state_.identified&&f.broker.pending.size()>0,"identity RX enables reads before any TX_RESULT");
    auto b3=frame(f.now);b3.data[5]=0x20;f.reader.acceptFrame(b3);f.now+=std::chrono::milliseconds(500);auto b5=frame(f.now,5);b5.data[3]=1;f.reader.acceptFrame(b5);
    const auto original=f.reader.state_.blocks[0].received;
    auto foreign=b3;for(int mode=0;mode<5;++mode){foreign=b3;foreign.received_at=f.now;if(mode==0)foreign.bus=1;if(mode==1)foreign.can_id=0x123;if(mode==2)foreign.flags=1;if(mode==3)foreign.flags=2;if(mode==4)foreign.data[0]=7;f.reader.acceptFrame(foreign);}
    ok &= check(f.reader.state_.blocks[0].received==original,"other IDs/bus/EXT/RTR/blocks never refresh or corrupt status");
    f.now+=std::chrono::milliseconds(2600);f.reader.setCapabilities(4);auto values=f.values();ok &= check(values.value("turn_left").toObject().value("active").isNull()&&values.value("low_fuel_lamp").toObject().value("active").toBool(),"03/05 keep independent original3000ms TTL");
    auto bad=frame(f.now);bad.dlc=7;f.reader.acceptFrame(bad);ok &= check(!f.reader.state_.blocks[0].valid&&f.reader.state_.blocks[1].valid,"addressed malformed03 invalidates only03");
    auto stale=frame(f.now-std::chrono::milliseconds(4000),5);f.reader.acceptFrame(stale);ok &= check(f.reader.state_.blocks[1].received==b5.received_at,"older queued block cannot overwrite newer sample");
    f.reader.invalidate(4);ok &= check(!f.reader.state_.identified&&f.values().value("low_fuel_lamp").toObject().value("active").isNull(),"session loss immediately invalidates both blocks and identity");
    const auto sent=f.sent.size();f.reader.stop();f.step(5000);ok &= check(f.sent.size()==sent,"stopped reader emits no read or automatic Return");return ok;
}
bool scheduleAndBudgets(){
    Fixture f;f.identify();bool ok=check(f.sent.size()==1&&QByteArray(reinterpret_cast<const char*>(f.sent[0].data.data()),8)==QByteArray::fromHex("021A9AAAAAAAAAAA"),"literal identity request goes through broker");
    f.step();f.step();const auto before=f.sent.size();f.step(5000);ok &= check(f.sent.size()==before+1,"late timer sends one next read, never catch-up burst");f.step(1);ok &= check(f.sent.size()==before+1,"no immediate retry after scheduled read");
    for(const auto& request:f.sent){const auto data=QByteArray(reinterpret_cast<const char*>(request.data.data()),8);ok &= check(request.bus==2&&request.flags==0&&request.can_id==0x255&&request.dlc==8&&(data==QByteArray::fromHex("021A9AAAAAAAAAAA")||data==QByteArray::fromHex("03AA0103AAAAAAAA")||data==QByteArray::fromHex("03AA0105AAAAAAAA")),"poller can produce only three allowlisted READ payloads, never AE/Return/reset");}
    ok &= check(f.sent[1].data[3]==3&&f.sent[2].data[3]==5,"03/05 alternate at500ms");
    f.broker.submit(DiagnosticSource::Gvret,1,1,0,0x123,QByteArray(),0);events();const auto at=f.sent.size();f.step();ok &= check(f.sent.size()==at,"competing B TX yields polling without disturbing passive RAW client connections");f.step(1000);ok &= check(f.sent.size()==at+1,"polling resumes on a new schedule after quiet window");
    for(const auto& event:f.audit)if(event.tx.source==DiagnosticSource::IpcRead)ok &= check(event.tx.client_generation==f.reader.state_.generation&&event.tx.client_request_id!=0,"polling has dedicated source/generation/token audit namespace");
    Fixture shared;shared.identify();for(int n=0;n<6;++n)ok &= shared.broker.submit(DiagnosticSource::Gvret,n,1,0,0x123,QByteArray(),0);events();shared.step();ok &= check(shared.sent.size()==7,"background poll cannot exceed B common7/s with external TX");
    Fixture credits;credits.identify();for(int n=0;n<63;++n){for(auto& times:credits.broker.request_times)times.clear();ok &= credits.broker.submit(DiagnosticSource::Elm,n,n%2?1:2,0,0x123,QByteArray(),0);events();}
    for(auto& times:credits.broker.request_times)times.clear();credits.reader.quiet_until_={};credits.step(2000);ok &= check(credits.broker.wire_contexts.size()==64&&credits.sent.size()==64,"B1/B2 polling and external clients share64 physical credits");
    Fixture unknown;unknown.identify();auto request=unknown.sent.first();T_CAN_TX_Result result;result.request_id=request.request_id;result.app_outcome_valid=true;result.outcome=AppTx::Outcome::Unknown;result.wire_credit_held=true;unknown.broker.accept_result(result,1);const auto count=unknown.sent.size();events();ok &= check(unknown.sent.size()==count,"UNKNOWN does not trigger immediate replay");unknown.step();ok &= check(unknown.sent.size()==count+1&&unknown.sent.last().request_id!=request.request_id,"next scheduled read is a new correlation");return ok;
}
bool actualIngressAndQueue(){
    OfflineFuelFixture f;CAN_TX_Broker broker;IpcRead::Options options;options.ttl_ms=100;IpcStatusReader reader(&broker,options);reader.start();reader.timer_.stop();
    QObject::connect(&f.manager,&UsbDeviceManager::sessionAuthorized,&reader,&IpcStatusReader::authorize);
    QObject::connect(&f.manager,&UsbDeviceManager::sessionInvalidated,&reader,&IpcStatusReader::invalidate);
    QObject::connect(&f.manager,&UsbDeviceManager::txCapabilitiesChanged,&reader,&IpcStatusReader::setCapabilities);
    QObject::connect(&f.manager,&UsbDeviceManager::txCapabilitiesChanged,&broker,&CAN_TX_Broker::set_tx_mask);
    QObject::connect(&broker,&CAN_TX_Broker::request_ready,&f.manager,&UsbDeviceManager::sendTx);
    QObject::connect(&f.stream,&CAN_Stream_Service::frame_received,&reader,&IpcStatusReader::acceptFrame);
    QObject::connect(&reader,&IpcStatusReader::changed,&f.bridge,&VehicleStateBridge::enqueueIpcStatus,Qt::DirectConnection);
    auto* worker=f.manager.devices_.value("OFFLINE_B")->worker;auto h=f.manager.devices_.value("OFFLINE_B")->hello;h.capabilities=0x60F;worker->hasHello_=true;worker->hello_=h;worker->activeBaud_=1000000;worker->clock_.start();
    QByteArray bytes;worker->writable_=[]{return true;};worker->writer_=[&](const QByteArray& value){bytes+=value;return value.size();};emit worker->helloReceived("OFFLINE_B",h);f.drain();reader.next_=IpcRead::Clock::now();reader.step();reader.timer_.stop();events();
    bool ok=check(bytes.size()==42,"real broker/manager/mock UART carries one42-byte identity request");
    f.frame(2,0x655,8,{4,0x5A,0x9A,0x20,4});f.drain();ok &= check(reader.state_.identified,"real USB codec→mailbox→RAW stream identity RX authorizes table");
    f.frame(2,0x555,8,{3,0,0,4,0xA0,0x20,4,0});QThread::msleep(150);f.drain();
    ok &= check(FrontendIpc::snapshot(f.state).value("ipc_status").toObject().value("fields").toObject().value("turn_left").toObject().value("active").isNull(),"queued already-expired USB frame/GUI delivery gets no new TTL");
    const auto generation=reader.state_.generation;const auto receipt=reader.state_.blocks[0].received;emit worker->helloReceived("OFFLINE_B",h);f.drain();
    ok &= check(reader.state_.generation==generation&&reader.state_.blocks[0].received==receipt,"identical HELLO does not reset identity or renew status TTL");
    usbv2::CanRx raw;raw.role=usbv2::Role::CanMulti;raw.bus=2;raw.raw.id=0x555;raw.raw.dlc=8;raw.raw.data={5,0,0,1};std::array<quint8,usbv2::kCanRxSize> wire{};usbv2::encodeCanRx(raw,wire);wire.back()^=1;for(auto b:wire)worker->ingestByte(b,0);f.drain();
    ok &= check(reader.state_.blocks[1].received==IpcRead::Clock::time_point{},"CRC-damaged CAN record never reaches reader; do not guess addressed block");
    f.lose(false);f.drain();ok &= check(!f.state.ipcStatus().identified,"USB-B loss coalesces UNKNOWN to frontend state");reader.stop();return ok;
}
bool configuration(){
    QTemporaryDir dir;auto path=dir.filePath("vehicle.ini");QFile file(path);if(!file.open(QIODevice::WriteOnly))return false;file.write("[Polling]\nenabled=false\ninterval_ms=700\nttl_ms=1500\n[Equipment]\nesp=true\nafl=true\n");file.close();auto options=IpcRead::Options::load(path);
    bool ok=check(!options.enabled&&!options.diagnostic_authority&&options.interval_ms==700&&options.ttl_ms==1500&&options.equipment.value("esp")&&options.equipment.value("afl"),"valid explicit disable selects legacy while config controls timing/equipment");
    if(!file.open(QIODevice::WriteOnly))return false;file.write("[Polling]\ninterval_ms=0\n");file.close();options=IpcRead::Options::load(path);
    CAN_TX_Broker broker;broker.set_tx_mask(4);IpcStatusReader reader(&broker,options);reader.start();reader.authorize(4);reader.setCapabilities(4);reader.next_=IpcRead::Clock::now();reader.step();reader.timer_.stop();
    ok &= check(!options.enabled&&options.diagnostic_authority&&!options.error.isEmpty()&&broker.queue.isEmpty()&&broker.pending.isEmpty(),"invalid configuration stops polling without releasing diagnostic authority");
    IpcRead::Snapshot cached;cached.options=options;cached.identified=true;cached.blocks[0].valid=true;cached.blocks[0].received=IpcRead::Clock::now();cached.blocks[0].raw[5]=4;
    const auto snapshot=IpcRead::json(cached);ok &= check(snapshot.value("authority")=="diagnostic"&&!snapshot.value("enabled").toBool()&&snapshot.value("fields").toObject().value("high_beam").toObject().value("active").isNull(),"configuration error cannot expose cached lamp data");
    options=IpcRead::Options::load(dir.filePath("missing.ini"));return check(ok&&options.enabled&&options.diagnostic_authority&&options.error.isEmpty(),"missing runtime INI preserves default diagnostic authority");
}
bool passiveInterleavings(){
    VehicleState state;VehicleStateBridge bridge(nullptr,&state);IpcRead::Snapshot status;status.generation=1;status.revision=1;status.identified=status.authorized=true;status.blocks[0].valid=true;status.blocks[0].raw[0]=3;status.blocks[0].received=IpcRead::Clock::now();
    V28CanUpdate passive;passive.high_beam_updated=true;passive.high_beam_enabled=true;passive.high_beam_received_at=IpcRead::Clock::now();passive.turn_signals_updated=true;passive.turn_signals_available=true;passive.left_turn_active=passive.right_turn_active=true;
    bool ok=true;for(bool reverse:{false,true}){
        ++status.revision;
        if(reverse){bridge.enqueueCanUpdate(passive);bridge.enqueueIpcStatus(status);}else{bridge.enqueueIpcStatus(status);bridge.enqueueCanUpdate(passive);}events();
        auto snap=FrontendIpc::snapshot(state);ok &= check(snap.value("indicators").toObject().value("high_beam_enabled").toObject().value("value").toBool()&&snap.value("ipc_status").toObject().value("fields").toObject().value("high_beam").toObject().value("active")==false,"both Qt queue orders preserve passive channel separately from authoritative diagnostic OFF");
    }
    ++status.generation;status.revision=1;status.identified=false;status.blocks={};bridge.enqueueIpcStatus(status);bridge.enqueueCanUpdate(passive);events();
    auto snap=FrontendIpc::snapshot(state);ok &= check(snap.value("ipc_status").toObject().value("fields").toObject().value("high_beam").toObject().value("active").isNull()&&state.indicators().value("high_beam_enabled").toBool(),"queued passive data after IPC invalidation does not repopulate diagnostic authority");
    auto old=status;--old.generation;old.identified=true;bridge.enqueueIpcStatus(old);events();ok &= check(!state.ipcStatus().identified,"old queued diagnostic generation cannot cross invalidation");return ok;
}
bool replay(const QString& path){
    QFile file(path);if(!file.open(QIODevice::ReadOnly))return check(false,"replay fixture opens");Fixture f;f.identify();int rows=0;bool ok=true;
    while(!file.atEnd()){const auto data=QByteArray::fromHex(file.readLine().trimmed());if(data.size()!=8)continue;auto raw=frame(f.now,quint8(data[0]));std::copy_n(data.cbegin(),8,raw.data.begin());f.reader.acceptFrame(raw);auto values=f.values();
        for(const auto& field:IpcRead::fields())if(field.block==raw.data[0]){const bool expected=bool(raw.data[field.byte]&field.mask)!=field.inverted;const auto active=values.value(field.name).toObject().value("active");ok &= active.isBool()&&active.toBool()==expected;}++rows;f.now+=std::chrono::milliseconds(1);
    }
    std::cout<<"IPC capture replay rows="<<rows<<'\n';return check(ok&&rows>0,"actual03/05 capture masks replay through current reader");
}
}
int main(int argc,char** argv){QCoreApplication app(argc,argv);
    if(app.arguments().contains("--snapshot")){Fixture f;f.identify();auto b=frame(f.now);b.data={3,0,0,4,0xA0,0x20,4,0};f.reader.acceptFrame(b);f.reader.acceptFrame(frame(f.now,5));std::cout<<QJsonDocument(IpcRead::json(f.reader.state_,f.now)).toJson(QJsonDocument::Compact).constData();return 0;}
    if(argc==2)return replay(QString::fromLocal8Bit(argv[1]))?0:1;
    bool ok=true;for(const auto& test:{masks,identityAndFreshness,scheduleAndBudgets,actualIngressAndQueue,configuration,passiveInterleavings})ok=test()&&ok;
    std::cout<<(ok?"IPC diagnostic READ integration PASS\n":"IPC diagnostic READ integration FAIL\n");return ok?0:1;}
