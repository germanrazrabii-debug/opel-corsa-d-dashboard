#include <QtCore>
#include <QtNetwork>
#include <QSerialPort>
#include <chrono>
#include <functional>
#include <iostream>
#define private public
#include "diagnostics/elm327_server.h"
#include "diagnostics/can_tx_broker.h"
#include "diagnostics/gvret_server.h"
#include "usb/usb_device_manager.h"
#undef private

namespace {
using Clock=std::chrono::steady_clock;
bool check(bool ok,const char* message){if(!ok)std::cerr<<"FAIL: "<<message<<'\n';return ok;}
bool spin(const std::function<bool()>& condition,int ms=3000){QElapsedTimer t;t.start();while(!condition()&&t.elapsed()<ms){QCoreApplication::processEvents();QThread::msleep(1);}return condition();}
T_RAW_CAN_Frame rx(QByteArray bytes,quint32 id=0x7E8,quint8 bus=2){T_RAW_CAN_Frame f;f.bus=bus;f.can_id=id;f.dlc=quint8(std::min<qsizetype>(8,bytes.size()));f.received_at=Clock::now();for(int n=0;n<f.dlc;++n)f.data[n]=quint8(bytes[n]);return f;}
struct Fixture {
    CAN_TX_Broker broker;
    ELM327_Server elm{2,2000};
    QTcpSocket peer;
    QVector<QByteArray> sent;
    QVector<qint64> sent_at;
    QElapsedTimer clock;
    bool acknowledge=true;
    int unknown_at=0,missing_ack_at=0,rejected=0,block=0,stmin=0,block_count=0;
    bool auto_fc=false;
    Fixture(bool bound=true){
        clock.start();broker.set_tx_mask(7);if(bound)elm.set_tx_broker(&broker);
        QObject::connect(&elm,&ELM327_Server::can_tx_requested,[this](quint64 token,quint8 bus,quint8 flags,quint32 id,const QByteArray& bytes,quint8 dlc){
            broker.submit(DiagnosticSource::Elm,token,bus,flags,id,bytes,dlc,elm.connection_generation(),token);
        });
        QObject::connect(&broker,&CAN_TX_Broker::tx_result,[this](DiagnosticSource source,quint64 token,const T_CAN_TX_Result& result){if(source==DiagnosticSource::Elm)elm.accept_tx_result(token,result);});
        QObject::connect(&broker,&CAN_TX_Broker::tx_rejected,[this](DiagnosticSource source,quint64 token,const QString& why){if(source==DiagnosticSource::Elm){++rejected;elm.accept_tx_rejection(token,why);}});
        QObject::connect(&broker,&CAN_TX_Broker::request_ready,[this](const T_CAN_TX_Request& request){
            const bool obd=request.can_id==0x7E0||request.can_id==0x7DF;
            QByteArray bytes(reinterpret_cast<const char*>(request.data.data()),request.dlc);
            if(obd){sent.append(bytes);sent_at.append(clock.elapsed());}
            if(!acknowledge||(obd&&missing_ack_at==sent.size()))return;
            T_CAN_TX_Result result;result.request_id=request.request_id;result.app_outcome_valid=true;
            result.outcome=obd&&unknown_at==sent.size()?AppTx::Outcome::Unknown:AppTx::Outcome::Sent;
            result.wire_credit_held=result.outcome==AppTx::Outcome::Unknown;
            broker.accept_result(result,0);
            if(obd&&auto_fc&&elm.request_active){
                const int pci=quint8(bytes[0])&0xF0;
                if(pci==0x10||(pci==0x20&&block&&++block_count>=block)){
                    block_count=0;QByteArray fc(8,0);fc[0]=0x30;fc[1]=char(block);fc[2]=char(stmin);
                    elm.accept_frame(rx(fc));
                }
            }
        });
        elm.start(QHostAddress::LocalHost,0);peer.connectToHost(QHostAddress::LocalHost,elm.server_port());
        spin([this]{return elm.client&&peer.state()==QTcpSocket::ConnectedState;});elm.echo=false;
    }
    ~Fixture(){elm.stop();}
    void poll(int bus=1){broker.submit(DiagnosticSource::IpcRead,100000+clock.elapsed(),quint8(bus),0,0x255,QByteArray(8,0),8);}
};

bool validation(){
    bool ok=true;Fixture f;
    f.elm.auto_format=false;
    const QList<QByteArray> invalid={"", "01-1", "01+1", "123", "01GG", QByteArray::fromHex("3031C380"), "01:02", QByteArray(18,'A'),QByteArray(8190,'A')};
    for(const auto& command:invalid){f.elm.process_obd(command);ok&=check(!f.elm.request_active&&f.sent.isEmpty()&&f.broker.queue.isEmpty(),"invalid/raw oversized input emits zero TX");}
    for(const auto& command:QList<QByteArray>{"00","007F80FF01020304"}){
        const int before=f.sent.size();f.elm.process_obd(command);ok&=check(spin([&]{return f.sent.size()==before+1;}),"CAF0 legal 1/8-byte payload transmitted");
        ok&=check(f.sent.last().left(command.size()/2)==QByteArray::fromHex(command),"CAF0 legal bytes preserved");f.elm.clear_request();
    }
    QByteArray decoded;for(const auto& command:QList<QByteArray>{"00","7F","80","FF","aAbB"})ok&=check(f.elm.parse_hex(command,decoded)&&decoded==QByteArray::fromHex(command),"strict hex preserves legal range");
    quint32 id=0;for(const auto& command:QList<QByteArray>{"+7E0","-001","0x7E0"})ok&=check(!f.elm.parse_id(command,id),"ID parser rejects signs/prefix");
    return ok;
}

bool iso(int length,int stmin,int block,bool concurrent,bool prefilled=false,int unknown=0){
    Fixture f;f.auto_fc=true;f.stmin=stmin;f.block=block;f.unknown_at=unknown;
    bool ok=true;
    if(prefilled){for(int n=0;n<7;++n)f.poll();ok&=check(spin([&]{return f.broker.queue.isEmpty();}),"pre-existing B poll window drains");}
    QTimer competing;competing.setInterval(200);
    if(concurrent){QObject::connect(&competing,&QTimer::timeout,[&]{if(f.broker.admission_delay_ms(1)==0)f.poll();});competing.start();}
    QByteArray payload(length,char(0xAA));payload[0]=0x2E;f.elm.process_obd(payload.toHex());
    const int count=1+(length-6+6)/7;
    ok&=check(spin([&]{return unknown?!f.elm.request_active:(f.sent.size()==count&&f.elm.outbound_payload.isEmpty()&&f.elm.active_tx_tokens.isEmpty());},10000),"ISO request completes bounded broker-aware schedule");
    competing.stop();
    ok&=check(f.rejected==0,"ELM has zero locally rejected partial frames");
    if(unknown){ok&=check(f.sent.size()==unknown&&!f.elm.request_active&&f.elm.pending_can_.isEmpty(),"UNKNOWN stops without retry/replay");}
    else {
        ok&=check(f.elm.request_active&&f.sent.size()==count,"48/49 byte capability retained");
        QByteArray reconstructed=f.sent[0].mid(2);
        for(int n=1;n<f.sent.size();++n){reconstructed+=f.sent[n].mid(1);if(n>1)ok&=check(f.sent_at[n]-f.sent_at[n-1]>=stmin,"peer STmin respected");}
        ok&=check(reconstructed.left(length)==payload,"complete ISO request payload preserved");
        f.elm.accept_frame(rx(QByteArray::fromHex("037F2E1300000000")));
        ok&=check(!f.elm.request_active,"fresh real reply finishes scheduled request");
    }
    std::cout<<"ISO length="<<length<<" STmin="<<stmin<<" BS="<<block<<" concurrent="<<concurrent<<" prefilled="<<prefilled<<" frames="<<f.sent.size()<<" rejected="<<f.rejected<<" elapsed_ms="<<f.clock.elapsed()<<'\n';
    return ok;
}

bool freshnessAndBounds(){
    bool ok=true;Fixture f;const auto old=Clock::now()-std::chrono::seconds(10);
    auto stale=rx(QByteArray::fromHex("04410C1AF8000000"));stale.received_at=old;
    f.elm.process_obd("010C");f.elm.accept_frame(rx(QByteArray::fromHex("04410C1AF8000000")));
    ok&=check(f.elm.request_active,"RX before broker dispatch cannot finish request");
    ok&=check(spin([&]{return !f.sent.isEmpty();}),"request dispatches");f.elm.accept_frame(stale);
    ok&=check(f.elm.request_active,"old original receipt with valid ID/payload rejected");
    auto missing=stale;missing.received_at={};f.elm.accept_frame(missing);ok&=check(f.elm.request_active,"missing receipt rejected");
    f.elm.accept_frame(rx(QByteArray::fromHex("04410C1AF8000000")));ok&=check(!f.elm.request_active,"post-dispatch RX accepted");
    f.elm.process_obd(QByteArray(49,0x2E).toHex());spin([&]{return f.sent.size()==2;});
    auto fc=rx(QByteArray::fromHex("3000000000000000"));fc.received_at=old;f.elm.accept_frame(fc);
    ok&=check(f.elm.awaiting_flow_control&&!f.elm.consecutive_timer->isActive(),"stale FC cannot unlock CF");f.elm.clear_request();
    f.elm.process_obd("0902");spin([&]{return f.sent.size()==3;});
    f.elm.accept_frame(rx(QByteArray::fromHex("100A49020156494E")));
    auto cf=rx(QByteArray::fromHex("2131323334000000"));cf.received_at=old;f.elm.accept_frame(cf);
    ok&=check(f.elm.request_active&&f.elm.assemblies.value(0x7E8).payload.size()==6,"stale CF cannot alter current assembly");
    f.elm.accept_frame(rx(QByteArray::fromHex("2131323334000000")));ok&=check(!f.elm.request_active,"fresh CF completes");
    f.elm.extended=true;f.elm.auto_flow_control=false;f.elm.request_id=0x18DA10F1;f.elm.process_obd("0902");spin([&]{return f.sent.size()==3&&f.elm.request_dispatched_;});
    for(int n=0;n<50000;++n){auto ff=rx(QByteArray::fromHex("1FFF49020156494E"),0x10000+n);ff.flags=CorsaCanProtocol::FLAG_EXTENDED;f.elm.accept_frame(ff);}
    qsizetype bytes=0;for(const auto& a:f.elm.assemblies)bytes+=a.total;
    ok&=check(f.elm.assemblies.size()<=16&&bytes<=16*4095,"50k distinct extended FF bounded to 16 / 65520 bytes");f.elm.clear_request();
    f.elm.extended=false;f.elm.request_id=0x7DF;f.elm.process_obd("0100");spin([&]{return f.elm.request_dispatched_;});
    for(int n=0;n<8;++n)f.elm.accept_frame(rx(QByteArray::fromHex("064100BE1FA81300"),0x7E8+n));
    ok&=check(f.elm.completed.size()==8,"all eight functional responders retained");f.elm.clear_request();
    f.elm.request_id=0x7E0;f.elm.process_obd(QByteArray(49,0x2E).toHex());spin([&]{return f.elm.request_dispatched_;});
    for(int n=0;n<4;++n)f.elm.accept_frame(rx(QByteArray::fromHex("3100000000000000")));
    ok&=check(!f.elm.request_active,"fourth WAIT terminates bounded WFTmax");
    f.elm.process_obd(QByteArray(49,0x2E).toHex());spin([&]{return f.elm.request_dispatched_;});f.elm.total_timer->start(35);
    QTimer waits;waits.setInterval(15);QObject::connect(&waits,&QTimer::timeout,[&]{f.elm.accept_frame(rx(QByteArray::fromHex("3100000000000000")));});waits.start();
    ok&=check(spin([&]{return !f.elm.request_active;},150),"total deadline wins despite WAIT inactivity restarts");
    return ok;
}

bool heldCredits(){
    Fixture f;f.acknowledge=false;bool ok=true;
    for(int window=0;window<10;++window){
        for(int n=0;n<7&&f.broker.wire_contexts.size()+f.broker.queue.size()<64;++n)f.poll();
        spin([&]{return f.broker.queue.isEmpty();});
        if(f.broker.wire_contexts.size()==64)break;
        // Age the test broker clock ledger, without modifying production limits.
        f.broker.request_times[1].clear();
    }
    ok&=check(f.broker.wire_contexts.size()==64,"fixture holds all 64 shared B wire credits");
    f.elm.timeout_ms=20;f.elm.process_obd(QByteArray(49,0x2E).toHex());
    ok&=check(f.sent.isEmpty()&&f.elm.pending_can_.size()==1,"no FF while credits unavailable");
    f.broker.release_wire_credit(f.broker.wire_contexts.keys().first());
    f.poll();ok&=check(f.broker.wire_contexts.size()==63&&f.broker.queue.isEmpty(),"competing B cannot steal sole reserved released credit");
    ok&=check(spin([&]{return f.sent.size()==1;}),"released shared credit admits exactly first frame");
    ok&=check(spin([&]{return !f.elm.request_active;},150),"missing controller outcome times out without CF/replay");
    ok&=check(f.sent.size()==1&&f.rejected==0,"no extra transmission after missing outcome");return ok;
}

bool timeoutBetweenFrames(){
    Fixture f;f.auto_fc=true;f.missing_ack_at=3;f.elm.timeout_ms=40;
    f.elm.process_obd(QByteArray(49,0x2E).toHex());
    bool ok=check(spin([&]{return !f.elm.request_active;},500),"missing outcome between CFs has bounded timeout");
    ok&=check(f.sent.size()==3&&f.rejected==0&&f.elm.pending_can_.isEmpty(),"missing outcome stops after current CF without replay");
    return ok;
}

bool saturatedReservation(){
    Fixture f;f.auto_fc=true;f.elm.process_obd(QByteArray(49,0x2E).toHex());
    bool ok=check(spin([&]{return f.sent.size()==7&&!f.elm.pending_can_.isEmpty();}),"eighth ISO frame waits at saturated rolling window");
    f.elm.admission_timer->stop();
    // Deterministically model the next window boundary, with the competitor
    // running first. It must not steal the transaction's last reserved slot.
    f.broker.request_times[1].clear();
    for(int n=0;n<20;++n)f.poll();
    ok&=check(f.broker.request_times[1].size()+f.broker.queue.size()==6,"saturated B competitor can consume only six unreserved slots");
    f.elm.dispatch_next_tx();
    ok&=check(spin([&]{return f.sent.size()==8&&f.elm.active_tx_tokens.isEmpty();}),"reserved next slot prevents partial ISO starvation");
    ok&=check(f.rejected==0&&f.elm.request_active&&f.broker.request_times[1].size()==7,"reserved plus competing admissions still obey exactly seven");
    f.elm.clear_request();ok&=check(!f.broker.reservations_[1].active,"request cleanup releases reservation");
    f.broker.request_times[1].clear();for(int n=0;n<7;++n)f.poll();
    ok&=check(f.broker.request_times[1].size()+f.broker.queue.size()==7,"all seven B slots available after request cleanup");
    return ok;
}

bool metadataRate(){
    GVRET_Server server;server.start(QHostAddress::LocalHost,0);QTcpSocket peer;peer.connectToHost(QHostAddress::LocalHost,server.server_port());
    bool ok=check(spin([&]{return server.client!=nullptr;}),"GVRET flood connects");
    QByteArray requests;for(int n=0;n<2000;++n)requests+=QByteArray::fromHex("F109");peer.write(requests);peer.flush();
    ok&=check(spin([&]{peer.readAll();return server.input_times_.size()>=1024;}),"metadata fills common 1024/s ledger");
    ok&=check(spin([&]{peer.readAll();return peer.state()==QTcpSocket::UnconnectedState;}),"1025th metadata command closes flood peer");
    ok&=check(server.input_times_.size()<=1024&&server.output.size()<=1024*1024,"GVRET existing bounded output/ledger retained");server.stop();return ok;
}

bool fragmentedPrompts(){
    ELM327_Server elm;elm.start(QHostAddress::LocalHost,0);
    // Real ELM behind a loopback proxy that delivers every output byte on a
    // separate timer tick, including the final prompt. No settling sleep.
    QTcpServer proxy;proxy.listen(QHostAddress::LocalHost,0);
    QTcpSocket backend,peer;QTcpSocket* front=nullptr;QByteArray delayed;
    QTimer fragments;fragments.setInterval(2);
    QObject::connect(&proxy,&QTcpServer::newConnection,[&]{
        front=proxy.nextPendingConnection();
        QObject::connect(front,&QTcpSocket::readyRead,[&]{backend.write(front->readAll());});
    });
    QObject::connect(&backend,&QTcpSocket::readyRead,[&]{delayed+=backend.readAll();if(!fragments.isActive())fragments.start();});
    QObject::connect(&fragments,&QTimer::timeout,[&]{if(front&&!delayed.isEmpty()){front->write(delayed.left(1));delayed.remove(0,1);}if(delayed.isEmpty())fragments.stop();});
    backend.connectToHost(QHostAddress::LocalHost,elm.server_port());peer.connectToHost(QHostAddress::LocalHost,proxy.serverPort());
    bool ok=check(spin([&]{return elm.client&&front&&backend.state()==QTcpSocket::ConnectedState;}),"fragmented AT proxy connects");
    QByteArray stream;
    auto command=[&](const QByteArray& bytes,const QByteArray& expected){
        QByteArray response;int prompts=0;
        for(char byte:bytes+'\r'){peer.write(&byte,1);peer.flush();QCoreApplication::processEvents();}
        const bool received=spin([&]{
            // Consume one byte at a time, including prompts arriving separately.
            if(peer.bytesAvailable()){const auto part=peer.read(1);response+=part;prompts+=part.count('>');}
            return prompts==1;
        });stream+=response;return check(received&&response==expected&&prompts==1,"fragmented command has exact single response boundary");
    };
    for(int n=0;n<10;++n){ok&=command("ATE0",n?"OK\r>":"ATE0\rOK\r>");ok&=command("ATRV","?\r>");ok&=command("ATSP6","OK\r>");}
    ok&=check(stream.count('>')==30&&peer.bytesAvailable()==0,"thirty prompts consumed exactly once");elm.stop();return ok;
}

struct OfflinePort final:QSerialPort {
    explicit OfflinePort(QObject* parent):QSerialPort(parent){}
    bool open(OpenMode mode)override{setOpenMode(mode);return true;}
    void close()override{setOpenMode(NotOpen);}
};
struct OfflineSocket final:QTcpSocket {
    OfflineSocket(){setOpenMode(ReadWrite);}
    qint64 writeData(const char*,qint64 count)override{return count;}
};
struct LayeredFixture {
    CAN_TX_Broker broker;UsbDeviceManager manager;ELM327_Server elm{2,2000};OfflineSocket socket;
    UsbSerialWorker* worker=nullptr;QHash<quint32,T_CAN_TX_Request> requests;
    QVector<Clock::time_point> serialized_at;QVector<int> serialized_bus;
    QVector<QByteArray> obd_sent;QVector<T_CAN_TX_Request> wire_requests;
    int dispatches=0,local_rejects=0,unknown_at=0;bool replies=true,flow=true;
    LayeredFixture(){
        auto* device=new UsbDeviceManager::Device;device->thread=new QThread;
        device->worker=new UsbSerialWorker("LAYERED_FAKE_ONLY");worker=device->worker;
        manager.devices_.insert("LAYERED_FAKE_ONLY",device);manager.attachRx(device,"LAYERED_FAKE_ONLY");
        delete worker->serial_;worker->serial_=new OfflinePort(worker);
        worker->writable_=[this]{return worker->serial_->isOpen();};
        worker->writer_=[this](const QByteArray& bytes)->qint64{
            usbv2::Control control;
            if(!usbv2::decodeControl(reinterpret_cast<const quint8*>(bytes.constData()),std::size_t(bytes.size()),control)||control.type!=usbv2::Type::TxRequest)return -1;
            quint32 id=0;for(int n=0;n<4;++n)id|=quint32(control.payload[n])<<(8*n);
            const auto request=requests.value(id);wire_requests.append(request);
            serialized_at.append(Clock::now());serialized_bus.append(request.bus);
            const bool obd=request.can_id==0x7E0;
            if(obd)obd_sent.append(QByteArray(reinterpret_cast<const char*>(request.data.data()),request.dlc));
            if(replies){const int code=obd&&unknown_at==obd_sent.size()?7:0;
                QTimer::singleShot(0,worker,[this,request,code]{
                    deliver(request,code);
                    if(flow&&code==0&&(request.data[0]&0xF0)==0x10)elm.accept_frame(rx(QByteArray::fromHex("3000000000000000")));
                });
            }
            return bytes.size();
        };
        elm.client=&socket;elm.echo=false;elm.set_tx_broker(&broker);broker.set_tx_mask(6);
        broker.set_dispatch_admission([this](quint8 bus){return manager.txAdmissionDelayMs(bus);});
        QObject::connect(&elm,&ELM327_Server::can_tx_requested,[this](quint64 token,quint8 bus,quint8 flags,quint32 id,const QByteArray& bytes,quint8 dlc){broker.submit(DiagnosticSource::Elm,token,bus,flags,id,bytes,dlc,elm.connection_generation(),token);});
        QObject::connect(&broker,&CAN_TX_Broker::request_ready,[this](const T_CAN_TX_Request& request){++dispatches;requests.insert(request.request_id,request);manager.sendTx(request);});
        QObject::connect(&manager,&UsbDeviceManager::txResultReceived,&broker,&CAN_TX_Broker::accept_result);
        QObject::connect(&manager,&UsbDeviceManager::txCreditReleased,&broker,&CAN_TX_Broker::release_wire_credit);
        QObject::connect(&manager,&UsbDeviceManager::txResultReceived,[this](const T_CAN_TX_Result& result,qint64){if(result.outcome==AppTx::Outcome::NotSent)++local_rejects;});
        QObject::connect(&broker,&CAN_TX_Broker::tx_result,[this](DiagnosticSource source,quint64 token,const T_CAN_TX_Result& result){if(source==DiagnosticSource::Elm)elm.accept_tx_result(token,result);});
        QObject::connect(&broker,&CAN_TX_Broker::tx_rejected,[this](DiagnosticSource source,quint64 token,const QString& why){if(source==DiagnosticSource::Elm)elm.accept_tx_rejection(token,why);});
        worker->openRuntimePort();
        usbv2::Hello hello;hello.role=usbv2::Role::CanMulti;hello.hardwareId=84461904674736ULL;hello.bootEpoch=10;hello.sessionToken=20;
        hello.capabilities=0xFFFFFFFF;hello.availableBusMask=6;hello.busCount=2;hello.buses[0]={1,95238};hello.buses[1]={2,33333};
        std::array<quint8,usbv2::kControlMaxSize> wire{};std::size_t size=0;usbv2::encodeHello(hello,wire,size);
        for(std::size_t n=0;n<size;++n)worker->ingestByte(wire[n],0);
        spin([this]{return manager.devices_.value("LAYERED_FAKE_ONLY")->hasHello;});
    }
    ~LayeredFixture(){elm.clear_request();elm.client=nullptr;worker->stop();for(int n=0;n<8;++n)QCoreApplication::processEvents();}
    void deliver(const T_CAN_TX_Request& request,int code=0){
        usbv2::Control result;result.type=usbv2::Type::TxResult;result.role=usbv2::Role::CanMulti;result.bus=request.bus;result.payloadLength=20;
        result.payload[4]=quint8(code);result.payload[5]=0xFF;
        for(int n=0;n<4;++n){result.payload[n]=quint8(request.request_id>>(8*n));result.payload[8+n]=quint8(request.can_id>>(8*n));}
        std::array<quint8,usbv2::kControlMaxSize> wire{};std::size_t size=0;usbv2::encodeControl(result,wire,size);
        for(std::size_t n=0;n<size;++n)worker->ingestByte(wire[n],0);
    }
    void poll(quint8 bus){if(broker.admission_delay_ms(bus)==0)broker.submit(DiagnosticSource::IpcRead,100000+dispatches,bus,0,0x255,QByteArray(8,0),8);}
    bool rolling()const{for(int n=7;n<serialized_at.size();++n)if(serialized_at[n]-serialized_at[n-7]<std::chrono::seconds(1))return false;return true;}
};

bool layeredIso(int length,int lag,bool concurrent){
    LayeredFixture f;bool ok=true;const int count=1+(length-6+6)/7;
    QTimer rivals;rivals.setInterval(35);int bus=1;
    if(concurrent){f.poll(1);f.poll(2);QObject::connect(&rivals,&QTimer::timeout,[&]{f.poll(quint8(bus));bus=bus==1?2:1;});rivals.start();}
    f.elm.process_obd(QByteArray(length,0x2E).toHex());
    if(lag)QThread::msleep(lag); // Reproducer injection: submit happened, drain has not.
    ok&=check(spin([&]{return !f.elm.request_active||(f.obd_sent.size()==count&&f.elm.active_tx_tokens.isEmpty());},8000),"layered ISO reaches definite results");
    rivals.stop();
    ok&=check(f.elm.request_active&&f.obd_sent.size()==count&&f.local_rejects==0,"real manager/worker retains complete48/49 ISO without local rejection");
    ok&=check(f.rolling(),"actual B1+B2 serializations never exceed seven per rolling second");
    if(concurrent){bool b1=false,b2=false;for(const auto& request:f.wire_requests)if(request.can_id==0x255){b1|=request.bus==1;b2|=request.bus==2;}
        ok&=check(b1&&b2,"both competing B1 and B2 requests actually serialize in the fullchain");}
    f.elm.accept_frame(rx(QByteArray::fromHex("037F2E1300000000")));
    ok&=check(!f.elm.request_active,"layered post-TX reply completes request");
    std::cout<<"LAYERED length="<<length<<" lag="<<lag<<" concurrent_B1_B2="<<concurrent<<" obd_writes="<<f.obd_sent.size()<<" all_writes="<<f.serialized_at.size()<<" local_rejects="<<f.local_rejects<<" rolling7="<<f.rolling()<<'\n';return ok;
}
bool layeredUnknownCancel(){
    bool ok=true;
    {LayeredFixture f;f.unknown_at=3;f.elm.process_obd(QByteArray(49,0x2E).toHex());
        ok&=check(spin([&]{return !f.elm.request_active;}),"layered UNKNOWN terminates ISO");
        ok&=check(f.obd_sent.size()==3&&f.rolling()&&!f.broker.reservations_[1].active,"layered UNKNOWN stops exactly current frame and releases reservation");}
    {LayeredFixture f;f.replies=false;f.elm.process_obd(QByteArray(49,0x2E).toHex());
        ok&=check(spin([&]{return f.obd_sent.size()==1;}),"layered first FF serialized");
        f.elm.accept_frame(rx(QByteArray::fromHex("3000000000000000")));
        for(int n=0;n<8;++n)QCoreApplication::processEvents();
        ok&=check(f.obd_sent.size()==1,"FC cannot bypass pending SENT in fullchain");
        f.elm.clear_request();f.deliver(f.wire_requests.first());for(int n=0;n<8;++n)QCoreApplication::processEvents();
        ok&=check(f.obd_sent.size()==1&&!f.elm.request_active&&!f.broker.reservations_[1].active,"late SENT after cancel cannot start CF");
        f.elm.process_obd("010C");f.elm.clear_request();for(int n=0;n<8;++n)QCoreApplication::processEvents();
        ok&=check(f.obd_sent.size()==1&&f.broker.queue.isEmpty(),"fullchain cancel before drain emits zero extra serialization");}
    return ok;
}
}
int main(int argc,char** argv){QCoreApplication app(argc,argv);bool ok=validation();
    ok&=iso(48,0,0,false);ok&=iso(49,0,0,false);ok&=iso(48,127,2,false);ok&=iso(49,127,2,true);
    ok&=iso(49,0,2,true,true);ok&=iso(49,0,0,false,false,3);
    ok&=freshnessAndBounds();ok&=heldCredits();ok&=timeoutBetweenFrames();ok&=saturatedReservation();ok&=metadataRate();ok&=fragmentedPrompts();
    for(int length:{48,49})for(int lag:{0,10,100})for(bool concurrent:{false,true})ok&=layeredIso(length,lag,concurrent);
    ok&=layeredUnknownCancel();
    std::cout<<(ok?"Diagnostics regressions PASS\n":"Diagnostics regressions FAIL\n");return ok?0:1;}
