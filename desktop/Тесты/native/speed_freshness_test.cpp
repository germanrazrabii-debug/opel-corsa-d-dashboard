#include "final/corsa_v28_decoder.h"
#include "final/vehicle_state_bridge.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QTextStream>
#include <cmath>
#include <iostream>

namespace {
bool expect(bool value, const char* message) {
    if (!value) std::cerr << "FAIL: " << message << '\n';
    return value;
}
void waitMs(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}
void flush(CorsaV28Decoder& decoder) { QMetaObject::invokeMethod(&decoder,"flush",Qt::DirectConnection); }
T_RAW_CAN_Frame speed() {
    T_RAW_CAN_Frame f; f.bus=0; f.can_id=0x3E9; f.dlc=8;
    f.data={0x19,0x48,0x8E,0x5F,0x19,0x3B,0x8E,0x1C};
    return f;
}
bool replay(const QString& path) {
    QFile file(path); if (!file.open(QIODevice::ReadOnly|QIODevice::Text)) return false;
    QTextStream input(&file); input.readLine();
    CorsaV28Decoder decoder; V28CanUpdate last;
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,[&](const V28CanUpdate& u){last=u;});
    int rows=0, rejected=0; bool ok=true; quint64 last_time=0, end=0, max_gap=0;
    while (!input.atEnd()) {
        const auto c=input.readLine().split(','); if(c.size()<15) return false;
        end=c[0].toULongLong();
        if(c[1]!="000003E9" || c[2]!="false" || c[3]!="Rx" || c[4]!="1" || c[5]!="8" || c[14]!="false") continue;
        auto f=speed(); for(int i=0;i<8;++i) f.data[i]=c[6+i].toUInt(nullptr,16);
        decoder.acceptFrame(f); flush(decoder);
        const int a=((f.data[0]&0x7F)<<8)|f.data[1], b=((f.data[4]&0x7F)<<8)|f.data[5];
        const bool valid=a<=16640 && b<=16640 && std::abs(a-b)<=128;
        ok &= last.speed_updated && last.speed_available==valid;
        if(valid) ok &= std::abs(last.speed_kmh-(a+b)/128.0)<1e-9; else ++rejected;
        if(rows) max_gap=qMax(max_gap,end-last_time); last_time=end; ++rows;
    }
    std::cout<<"REPLAY rows="<<rows<<" rejected_pairs="<<rejected<<" max_gap_us="<<max_gap
             <<" final_source_us="<<last_time<<" capture_end_us="<<end<<"\n";
    return expect(ok && rows==3999 && end-last_time>40000000,"CSV source replay preserves formula and identifies stale tail");
}
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    VehicleState state; VehicleStateBridge bridge(nullptr,&state); CorsaV28Decoder decoder;
    V28CanUpdate last; int updates=0;
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,&bridge,&VehicleStateBridge::applyCanUpdate);
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,[&](const V28CanUpdate& u){last=u;if(u.speed_updated)++updates;});
    auto feed=[&](const T_RAW_CAN_Frame& f){decoder.acceptFrame(f);flush(decoder);};
    bool ok=expect(!state.speedAvailable(),"startup speed is unknown ");
    feed(speed());
    ok &= expect(state.speedAvailable() && state.speedKmh()==101.0234375,"literal OBD-correlated payload uses original scale");
    const int before=updates;
    for(int bus:{1,2,3}){auto f=speed();f.bus=bus;feed(f);}
    for(int flags:{1,2,3,4,128}){auto f=speed();f.flags=flags;feed(f);}
    for(int dlc=0;dlc<=9;++dlc){if(dlc==8)continue;auto f=speed();f.dlc=dlc;feed(f);}
    auto other=speed();other.can_id=0x103E9;feed(other);
    ok &= expect(updates==before,"wrong bus/flags/ID/nonexact DLC cannot update speed");
    waitMs(600);other.can_id=0xC9;other.data={};feed(other);
    ok &= expect(!last.speed_updated,"RPM aggregate has no speed source marker");
    waitMs(500);
    ok &= expect(!state.speedAvailable() && state.speedKmh()==101.0234375,"unrelated CAN cannot keep old speed available");
    auto zero=speed();zero.data={};feed(zero);
    ok &= expect(state.speedAvailable() && state.speedKmh()==0,"fresh zero is valid standstill");
    waitMs(600);feed(zero);waitMs(600);
    ok &= expect(state.speedAvailable(),"repeated unchanged zero refreshes source freshness");
    auto invalid=speed();invalid.data[4]=0;invalid.data[5]=0;feed(invalid);
    ok &= expect(!state.speedAvailable(),"disagreeing pair invalidates immediately");
    feed(speed());auto delayed=last;delayed.speed_received_at=std::chrono::steady_clock::now()-std::chrono::milliseconds(1100);
    bridge.applyCanUpdate(delayed);
    ok &= expect(!state.speedAvailable(),"late queued GUI delivery consumes TTL instead of restarting it");
    decoder.acceptFrame(speed());decoder.invalidateSpeed(1);state.invalidateSpeed(1);flush(decoder);
    ok &= expect(!state.speedAvailable(),"A session reset cancels pending sample revival");
    feed(speed());state.invalidateSpeed(6);decoder.invalidateSpeed(6);
    ok &= expect(state.speedAvailable(),"B session loss preserves A speed");
    if(argc>1)ok &= replay(app.arguments()[1]);
    return ok?0:1;
}
