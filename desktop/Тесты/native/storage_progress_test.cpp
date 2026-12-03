#include <QtCore>
#include <QtSql>
#include <array>
#define private public
#include "storage/can_frame_logger.h"
#undef private
#include "can/can_stream_service.h"
#include "protocol/can_wire_codec.h"
#include <iostream>

namespace {
bool check(bool ok,const char* why){if(!ok)std::cerr<<"FAIL: "<<why<<'\n';return ok;}
struct Row {quint64 sequence=0,gap=0,epoch=0;int ambiguous=0,bus=0;QByteArray data;};
QVector<Row> readRows(const QString& path) {
    const auto name=QUuid::createUuid().toString();auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(path);
    QVector<Row> rows;
    if(db.open()){
        QSqlQuery q(db);
        if(q.exec("SELECT sequence,missed_before,epoch_id,gap_ambiguous,bus,data FROM can_frames ORDER BY record_id"))
            while(q.next())rows.append({q.value(0).toULongLong(),q.value(1).toULongLong(),q.value(2).toULongLong(),q.value(3).toInt(),q.value(4).toInt(),q.value(5).toByteArray()});
    }
    db.close();db=QSqlDatabase();QSqlDatabase::removeDatabase(name);return rows;
}
quint64 gaps(const QVector<Row>& rows){quint64 total=0;for(const auto& row:rows)total+=row.gap;return total;}
struct Fixture {
    QTemporaryDir temporary;
    BOUNDED_Ring<T_STORED_CAN_Frame> ring{2};
    CAN_Stream_Service stream{&ring};
    CAN_Frame_Logger logger{&ring};
    QString path=temporary.filePath("progress.sqlite");
    quint64 timestamp=0;
    Fixture(){
        QObject::connect(&stream,&CAN_Stream_Service::epoch_started,&logger,&CAN_Frame_Logger::register_epoch);
        logger.start(path,"progress");
    }
    void submit(quint64 sequence,bool usb=true,int bus=0){
        T_RAW_CAN_Frame frame;frame.bus=bus;frame.can_id=0x123;frame.dlc=8;
        frame.data={0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88};
        frame.sequence=usb?static_cast<quint16>(sequence):static_cast<quint32>(sequence);
        frame.timestamp_us=++timestamp;
        if(usb)stream.accept_usb_frame(frame);
        else {T_Packet packet;packet.id=TelemetryIds::RAW_CAN_FRAME;CAN_WIRE::encode_raw_frame(frame,packet.value);stream.accept_packet(T_CLIENT::CAN,packet);}
    }
    void drain(){QMetaObject::invokeMethod(&logger,"drain",Qt::DirectConnection);}
    QVector<Row> finish(){logger.stop();return readRows(path);}
};

bool knownLoss(int count,bool usb,bool persistFirst=true){
    Fixture f;const quint64 start=usb?1:0xFFFFFFF0ULL;
    f.submit(start,usb);if(persistFirst)f.drain();
    for(int n=1;n<count;++n)f.submit(start+n,usb);
    const auto rows=f.finish();bool ok=check(rows.size()==(persistFirst?3:2),"known-loss row count");
    ok &= check(gaps(rows)==static_cast<quint64>(count-rows.size()),"every known ring eviction persists across arbitrary raw wraps");
    for(const auto& row:rows)ok &= check(row.ambiguous==0 && row.data==QByteArray::fromHex("1122334455667788"),"continuous observed progress is exact and raw data unchanged");
    if(!rows.isEmpty())ok &= check(rows.last().sequence==(usb?quint16(start+count-1):quint32(start+count-1)),"raw sequence is not replaced by ordinal");
    std::cout<<"observed="<<count<<" bits="<<(usb?16:32)<<" rows="<<rows.size()<<" persisted_loss="<<gaps(rows)<<'\n';return ok;
}
bool busesAndEpochs(){
    bool ok=true;
    {
        Fixture f;f.submit(1,true,0);f.submit(1,true,1);f.drain();
        for(int n=2;n<=40000;++n){f.submit(n,true,0);f.submit(n,true,1);}
        auto rows=f.finish();ok &= check(rows.size()==4 && gaps(rows)==79996,"interleaved buses maintain independent progress through a shared ring");
        if(rows.size()==4)ok &= check(rows[2].bus==0 && rows[3].bus==1 && rows[2].gap==39998 && rows[3].gap==39998,"per-bus known losses remain exact");
    }
    {
        Fixture f;f.submit(1);f.drain();for(int n=2;n<=40000;++n)f.submit(n);
        f.stream.client_connected(T_CLIENT::CAN);for(int n=100;n<=110;++n)f.submit(n);
        const auto rows=f.finish();ok &= check(rows.size()==3 && gaps(rows)==40008,"epoch reset cannot hide evicted tail from earlier epoch");
        if(rows.size()==3)ok &= check(rows[0].epoch!=rows[1].epoch && rows[1].sequence==109 && rows[1].ambiguous==1
            && rows[2].ambiguous==0,"epoch crossing preserves raw reset and flags unknown transport interval only once");
    }
    return ok;
}
bool transportAmbiguity(){
    bool ok=true;
    {
        Fixture f;f.submit(1);f.drain();f.submit(4);f.drain();f.submit(5);
        const auto rows=f.finish();ok &= check(rows.size()==3 && rows[1].gap==2 && rows[1].ambiguous==1
            && rows[2].gap==0 && rows[2].ambiguous==0,"transport modulo gap is a lower bound, not an exact whole-wrap claim");
    }
    {
        Fixture f;f.submit(100);f.drain();f.submit(100+32768); // Half-range fence is rejected.
        for(int n=0;n<40000;++n)f.submit(100+32769+n);
        const auto rows=f.finish();ok &= check(rows.size()==3 && gaps(rows)==39998,"half-range uncertainty does not erase known ring losses");
        if(rows.size()==3)ok &= check(rows[1].ambiguous==1 && rows[2].ambiguous==0,"ambiguity survives loss of its original carrier frame");
    }
    return ok;
}
bool retryBaseline(){
    Fixture f;f.submit(1);f.drain();
    for(int n=2;n<=102;++n)f.submit(n);
    const auto name=QUuid::createUuid().toString();auto lock=QSqlDatabase::addDatabase("QSQLITE",name);lock.setDatabaseName(f.path);
    bool ok=lock.open();QSqlQuery writer(lock),settings(f.logger.database);settings.exec("PRAGMA busy_timeout=1");
    ok &= writer.exec("BEGIN IMMEDIATE");f.drain();
    ok &= check(f.logger.retry_batch.size()==2 && f.logger.persisted_sequences[0].progress.admitted==1,"failed transaction does not advance committed progress baseline");
    for(int n=103;n<=70000;++n)f.submit(n);
    ok &= writer.exec("COMMIT");writer=QSqlQuery();lock.close();lock=QSqlDatabase();QSqlDatabase::removeDatabase(name);
    settings=QSqlQuery();f.drain();const auto rows=f.finish();
    ok &= check(rows.size()==5 && gaps(rows)==69995,"retried batch plus later wrap/loss is counted exactly once");
    for(const auto& row:rows)ok &= check(row.ambiguous==0,"SQL retry does not invent transport ambiguity");return ok;
}
bool migration(){
    Fixture f;f.submit(65534);auto original=f.finish();if(original.size()!=1)return check(false,"migration fixture initial row");
    const auto name=QUuid::createUuid().toString();auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(f.path);bool ok=db.open();QSqlQuery q(db);
    ok &= q.exec("DROP TRIGGER can_frames_gap_insert");ok &= q.exec("DROP TRIGGER can_frames_gap_update");
    ok &= q.exec("ALTER TABLE can_frames DROP COLUMN gap_ambiguous");ok &= q.exec("PRAGMA user_version=4");q.finish();
    f.logger.start(f.path,"migration");ok &= check(f.logger.ready(),"existing v4 database migrates to current schema");
    q.exec("PRAGMA user_version");ok &= q.next() && q.value(0).toInt()==6;q.finish();
    auto migrated=readRows(f.path);
    ok &= check(migrated.size()==1 && migrated[0].sequence==original[0].sequence && migrated[0].data==original[0].data
        && migrated[0].gap==original[0].gap && migrated[0].ambiguous==1,"old raw/sequence/loss row preserved and marked uncertain");
    CAN_Stream_Service fresh(&f.ring);QObject::connect(&fresh,&CAN_Stream_Service::epoch_started,&f.logger,&CAN_Frame_Logger::register_epoch);
    T_RAW_CAN_Frame frame;frame.can_id=0x123;frame.sequence=1;frame.timestamp_us=1;fresh.accept_usb_frame(frame);f.drain();
    q.exec("SELECT gap_ambiguous FROM can_frames WHERE session_id='migration'");ok &= q.next() && q.value(0).toInt()==0;q.finish();
    ok &= check(!q.exec("UPDATE can_frames SET gap_ambiguous=2 WHERE session_id='migration'"),"v5 rejects invalid uncertainty flag");q.finish();
    f.logger.stop();q=QSqlQuery();db.close();db=QSqlDatabase();QSqlDatabase::removeDatabase(name);return check(ok,"additive v4 migration keeps history and records new exact progress");
}
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);bool ok=true;
    for(int count:{40000,65536,65537,131075})ok &= knownLoss(count,true);
    ok &= knownLoss(70000,true,false);ok &= knownLoss(70000,false);
    ok &= busesAndEpochs();ok &= transportAmbiguity();ok &= retryBaseline();ok &= migration();
    std::cout<<(ok?"Storage extended-progress / lower-bound / ambiguity PASS\n":"Storage progress FAIL\n");return ok?0:1;
}
