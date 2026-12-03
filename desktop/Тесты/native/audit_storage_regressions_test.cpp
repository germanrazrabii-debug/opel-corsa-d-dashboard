#include <QtCore>
#include <QtSql>
#include <array>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#define private public
#include "storage/can_frame_logger.h"
#include "usb/usb_device_manager.h"
#undef private
#include "can/can_stream_service.h"
#include "util/coalesced_diagnostics.h"
#include <iostream>

namespace {
bool check(bool ok,const char* text){if(!ok)std::cerr<<"FAIL: "<<text<<'\n';return ok;}
struct Fixture {
    QTemporaryDir temporary;
    BOUNDED_Ring<T_STORED_CAN_Frame> ring{16};
    CAN_Stream_Service stream{&ring};
    CAN_Frame_Logger logger{&ring};
    QString path=temporary.filePath("storage.sqlite");
    QString connection=QUuid::createUuid().toString();
    QSqlDatabase observer;
    quint64 drops=0;
    QStringList errors;
    Fixture(){
        QObject::connect(&stream,&CAN_Stream_Service::epoch_started,&logger,&CAN_Frame_Logger::register_epoch);
        QObject::connect(&logger,&CAN_Frame_Logger::storage_frames_dropped,[this](quint64 n){drops+=n;});
        QObject::connect(&logger,&CAN_Frame_Logger::storage_error,[this](const QString& text){errors.append(text);});
        logger.start(path,"regression");logger.drain_timer->stop();
        QSqlQuery settings(logger.database);settings.exec("PRAGMA busy_timeout=1");
        observer=QSqlDatabase::addDatabase("QSQLITE",connection);observer.setDatabaseName(path);observer.open();
    }
    ~Fixture(){logger.stop();observer.close();observer=QSqlDatabase();QSqlDatabase::removeDatabase(connection);}
    bool sql(const QString& text){QSqlQuery q(observer);return q.exec(text);}
    qint64 count(const QString& table){QSqlQuery q(observer);if(!q.exec("SELECT COUNT(*) FROM "+table)||!q.next())return -1;return q.value(0).toLongLong();}
    void send(int seq){T_RAW_CAN_Frame f;f.bus=0;f.can_id=0x123;f.dlc=1;f.data[0]=0x42;f.sequence=seq;f.timestamp_us=seq;stream.accept_usb_frame(f);}
    void drain(){QMetaObject::invokeMethod(&logger,"drain",Qt::DirectConnection);}
};
bool epochLock(){
    Fixture f;f.send(1);f.drain();bool ok=check(f.count("can_frames")==1,"initial RAW fixture");
    ok &= f.sql("BEGIN IMMEDIATE");f.stream.client_connected(T_CLIENT::CAN);f.send(2);f.drain();
    for(int retry=0;retry<5;++retry)f.drain();
    ok &= check(f.logger.pending_epochs.size()==1 && f.logger.retry_batch.size()==1,"indefinite metadata lock retains one bounded metadata and RAW retry across failures");
    ok &= check(f.count("can_frames")==1,"writer lock commits no partial RAW");
    ok &= check(!f.logger.ready(),"metadata writer failure reports unhealthy readiness");
    ok &= f.sql("COMMIT");f.drain();f.drain();f.send(3);f.send(4);f.drain();f.drain();
    const auto rows=f.count("can_frames"),epochs=f.count("can_stream_epochs");
    std::cout<<"epoch_lock rows="<<rows<<" epochs="<<epochs<<" drops="<<f.drops<<" ready="<<f.logger.ready()<<'\n';
    ok &= check(rows==4 && epochs==2 && f.drops==0 && f.logger.ready(),"temporary epoch lock recovers all RAW without another epoch");
    return ok;
}
bool rollback(){
    Fixture f;bool ok=f.sql("CREATE TRIGGER injected_failure BEFORE INSERT ON can_frames BEGIN SELECT RAISE(ABORT,'test injected row failure'); END");
    f.send(1);f.drain();
    ok &= check(f.count("can_frames")==0 && f.count("can_stream_epochs")==0,"RAW failure rolls epoch metadata back atomically");
    ok &= f.sql("DROP TRIGGER injected_failure");f.drain();
    ok &= check(f.count("can_frames")==1 && f.count("can_stream_epochs")==1 && f.drops==0,"same retry commits epoch and RAW after rollback");
    ok &= check(!f.sql("INSERT INTO can_frames(session_id,epoch_id,computer_time_ms,esp_timestamp_us,bus,sequence,can_id,flags,dlc,data,missed_before,gap_ambiguous) VALUES('regression',999,1,1,0,2,291,0,1,zeroblob(8),0,0)"),"missing-epoch validation trigger remains active");
    return ok;
}
bool boundedStop(){
    Fixture f;bool ok=f.sql("BEGIN IMMEDIATE");
    f.send(1);f.drain();QElapsedTimer clock;clock.start();f.logger.stop();
    ok &= check(clock.elapsed()<1000 && f.drops==1 && f.logger.pending_epochs.empty(),"permanent lock has bounded shutdown and explicit RAW loss");
    f.sql("ROLLBACK");std::cout<<"bounded_stop elapsed_ms="<<clock.elapsed()<<" dropped="<<f.drops<<'\n';return ok;
}
bool boundedMetadata(){
    BOUNDED_Ring<T_STORED_CAN_Frame> ring{16};CAN_Frame_Logger logger(&ring);int errors=0;
    QObject::connect(&logger,&CAN_Frame_Logger::storage_error,[&](const QString&){++errors;});
    for(int i=0;i<2000;++i){T_CAN_STREAM_Epoch e;e.epoch_id=i+1;logger.register_epoch(e);}
    const auto size=logger.pending_epochs.size();
    T_CAN_STREAM_Epoch duplicate;duplicate.epoch_id=1;logger.register_epoch(duplicate);
    bool ok=check(size==256 && logger.pending_epochs.size()==256 && errors==1744,"pending epoch queue fixed at 256, duplicate coalesced, excess explicitly reported");
    logger.stop();ok &= check(logger.pending_epochs.empty(),"not-started logger releases pending metadata with bounded shutdown");return ok;
}
bool lifecycleRetry(){
    Fixture f;f.send(1);
    T_CAN_BUS_Lifecycle event;event.bus=0;event.event=static_cast<decltype(event.event)>(1);
    f.logger.register_bus_lifecycle(event,1,1);
    bool ok=f.sql("BEGIN IMMEDIATE");f.drain();
    ok &= check(f.count("can_stream_epochs")==0 && f.count("can_bus_lifecycle")==0,"locked epoch and lifecycle remain uncommitted");
    ok &= f.sql("COMMIT");f.drain();
    ok &= check(f.count("can_stream_epochs")==1 && f.count("can_frames")==1 && f.count("can_bus_lifecycle")==1,"dependent lifecycle shares ordered metadata retry transaction");
    return ok;
}
bool lifecycleWireRejection(){
    Fixture f;f.send(1);f.drain();
    UsbSerialWorker serial("AUDIT_OFFLINE_NO_OPEN");serial.activeBaud_=1000000;
    UsbDeviceManager manager;UsbDeviceManager::Device device;device.worker=&serial;
    manager.devices_.insert(serial.portName(),&device);manager.attachRx(&device,serial.portName());
    int delivered=0;
    QObject::connect(&manager,&UsbDeviceManager::lifecycleReceived,&f.logger,
        [&](const T_CAN_BUS_Lifecycle& e,quint64 epoch,qint64 pc){++delivered;f.logger.register_bus_lifecycle(e,epoch,pc);});
    usbv2::Hello hello;hello.role=usbv2::Role::CanHigh;hello.hardwareId=44785001633520ULL;
    hello.bootEpoch=1;hello.sessionToken=2;hello.availableBusMask=1;hello.busCount=1;
    hello.buses[0].bus=0;hello.buses[0].bitrate=500000;
    hello.capabilities=usbv2::kCapCanRx|usbv2::kCapHealth|usbv2::kCapLifecycle;
    std::array<std::uint8_t,usbv2::kControlMaxSize> bytes{};std::size_t size=0;
    bool ok=check(usbv2::encodeHello(hello,bytes,size),"real HELLO encoded");
    for(std::size_t i=0;i<size;++i)serial.ingestByte(bytes[i],0);
    manager.drainRx(serial.portName(),device.rx);
    ok &= check(serial.hasHello_&&device.hasHello,"real worker and manager accept fixture HELLO without opening COM");
    usbv2::Control error;error.type=usbv2::Type::Error;error.role=usbv2::Role::CanHigh;error.bus=0;error.payloadLength=20;
    error.payload[0]=1;error.payload[1]=8;
    ok &= check(usbv2::encodeControl(error,bytes,size),"CRC-valid state8 ERROR encoded");
    for(std::size_t i=0;i<size;++i)serial.ingestByte(bytes[i],1);
    manager.drainRx(serial.portName(),device.rx);
    f.send(2);f.drain();f.drain();f.send(3);f.drain();f.drain();
    f.stream.client_connected(T_CLIENT::CAN);f.send(4);f.drain();f.drain();
    ok &= check(delivered==1 && f.count("can_frames")==4 && f.count("can_stream_epochs")==2
        && f.logger.pending_lifecycles.empty() && f.drops==0 && f.logger.ready()
        && f.errors.join(" ").contains("lifecycle rejected: invalid metadata"),"wire lifecycle state8 explicitly rejected; same/new epoch RAW commits without restart");
    std::cout<<"RC03_WIRE delivered="<<delivered<<" rows="<<f.count("can_frames")<<" epochs="<<f.count("can_stream_epochs")
        <<" pending_lifecycle="<<f.logger.pending_lifecycles.size()<<" dropped="<<f.drops<<" ready="<<f.logger.ready()<<'\n';
    manager.devices_.remove(serial.portName());return ok;
}
bool lifecycleConstraints(){
    Fixture f;f.send(1);
    T_CAN_BUS_Lifecycle event;event.bus=3;f.logger.register_bus_lifecycle(event,1,1);
    event.bus=0;event.event=static_cast<decltype(event.event)>(0);f.logger.register_bus_lifecycle(event,1,1);
    event.event=static_cast<decltype(event.event)>(7);f.logger.register_bus_lifecycle(event,1,1);
    event.event=static_cast<decltype(event.event)>(1);event.state_flags=8;f.logger.register_bus_lifecycle(event,1,1);
    bool ok=check(f.logger.pending_lifecycles.empty()&&f.errors.size()==4,"invalid bus/event/state rejected before enqueue with diagnostic");
    event.state_flags=0;
    f.logger.register_bus_lifecycle(event,1,1);f.logger.register_bus_lifecycle(event,999,1);f.logger.register_bus_lifecycle(event,1,2);
    ok &= f.sql("CREATE TRIGGER injected_failure BEFORE INSERT ON can_frames BEGIN SELECT RAISE(ABORT,'RC03 RAW rollback'); END");
    f.drain();
    ok &= check(f.logger.pending_lifecycles.size()==2 && f.count("can_bus_lifecycle")==0
        && f.count("can_stream_epochs")==0 && f.count("can_frames")==0
        && f.errors.join(" ").contains("SQLite constraint epoch=999"),"only missing-epoch lifecycle quarantined; valid metadata and RAW roll back atomically");
    ok &= f.sql("DROP TRIGGER injected_failure");f.drain();
    ok &= check(f.count("can_bus_lifecycle")==2 && f.count("can_frames")==1 && f.count("can_stream_epochs")==1
        && f.logger.pending_lifecycles.empty() && f.drops==0 && f.logger.ready(),"valid metadata and RAW retry together after one-row constraint rejection");
    ok &= check(!f.sql("INSERT INTO can_bus_lifecycle(session_id,epoch_id,computer_time_ms,esp_timestamp_us,bus,event,state_flags,sequence,reason) VALUES('regression',1,1,1,0,1,8,1,0)"),"lifecycle CHECK remains enforced by SQLite");
    f.stream.client_connected(T_CLIENT::CAN);f.send(2);f.drain();
    ok &= check(f.count("can_frames")==2&&f.count("can_stream_epochs")==2&&f.logger.ready(),"later valid epoch commits after constraint quarantine without restart");
    std::cout<<"RC03_CONSTRAINT rows="<<f.count("can_frames")<<" epochs="<<f.count("can_stream_epochs")
        <<" lifecycle_rows="<<f.count("can_bus_lifecycle")<<" dropped="<<f.drops<<" ready="<<f.logger.ready()<<'\n';return ok;
}
#ifndef CORSA_STORAGE_BASELINE_PROBE
int diagnosticChild(QCoreApplication& app){
    auto sink=std::make_shared<CoalescedDiagnostics>(&app);
    Fixture f;
    QObject::connect(&f.logger,&CAN_Frame_Logger::storage_error,&app,[sink](const QString& text){sink->submit(12,"[CAN_DB] "+text);},Qt::DirectConnection);
    QObject::connect(&f.logger,&CAN_Frame_Logger::storage_frames_dropped,&app,[sink](quint64 n){sink->submit(13,"[CAN_DB] Dropped RAW CAN frames",n);},Qt::DirectConnection);
    bool ok=f.sql("CREATE TRIGGER injected_failure BEFORE INSERT ON can_frames BEGIN SELECT RAISE(ABORT,'persistent_test_RAW'); END");
    f.send(1);f.drain();f.drain();
    // Exercise the ordinary one-second main-thread sink as well as shutdown.
    QEventLoop loop;QTimer::singleShot(1200,&loop,&QEventLoop::quit);loop.exec();
    ok &= f.sql("CREATE TRIGGER injected_tx_failure BEFORE INSERT ON can_tx_audit BEGIN SELECT RAISE(ABORT,'persistent_test_TX'); END");
    DiagnosticTxEvent event;f.logger.enqueue_tx_event(event);f.logger.drain_tx_events();
    for(int i=0;i<100000;++i)sink->submit(11,QString(1000,'x'),2);
    f.logger.stop();sink->flushPending();return ok?0:1;
}
bool persistentDiagnostics(){
    const QString path=QDir(QCoreApplication::applicationDirPath()).filePath("logs/startup.log");
    QDir().mkpath(QFileInfo(path).absolutePath());
    {QFile prefill(path);if(!prefill.open(QIODevice::WriteOnly))return check(false,"diagnostic fixture writable");prefill.write(QByteArray(600*1024,'z'));prefill.write("\n");}
    QProcess child;child.setStandardOutputFile(QProcess::nullDevice());child.setStandardErrorFile(QProcess::nullDevice());
    child.start(QCoreApplication::applicationFilePath(),{"--diagnostic-child"});
    bool ok=check(child.waitForStarted() && child.waitForFinished(10000) && child.exitCode()==0,"storage fault child exits normally with stderr NUL");
    QFile log(path);ok &= log.open(QIODevice::ReadOnly);const QByteArray text=log.readAll();
    ok &= check(text.contains("persistent_test_RAW") && text.contains("persistent_test_TX") && text.contains("Dropped RAW CAN frames")
        && text.contains("total=1") && text.contains("TX audit shutdown dropped"),"actual RAW error/drop and TX error/shutdown reach persistent sink under NUL");
    ok &= check(text.contains("x100000 total=200000") && text.size()<513*1024,"diagnostics coalesce flood counts and preserve bounded rotation");
    std::cout<<"persistent_diagnostics child_stderr=NUL log_bytes="<<text.size()<<" flood_events=100000\n";return ok;
}
#endif
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
#ifndef CORSA_STORAGE_BASELINE_PROBE
    if(app.arguments().contains("--diagnostic-child"))return diagnosticChild(app);
#endif
    bool ok=epochLock();ok &= rollback();ok &= boundedStop();ok &= boundedMetadata();ok &= lifecycleRetry();
    ok &= lifecycleWireRejection();ok &= lifecycleConstraints();
#ifndef CORSA_STORAGE_BASELINE_PROBE
    ok &= persistentDiagnostics();
#endif
    std::cout<<(ok?"Audit storage regressions PASS\n":"Audit storage regressions FAIL\n");return ok?0:1;
}
