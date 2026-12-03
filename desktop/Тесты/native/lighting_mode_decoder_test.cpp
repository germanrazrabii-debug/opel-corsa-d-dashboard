#include "final/corsa_v28_decoder.h"
#include "final/vehicle_state_bridge.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QMetaObject>
#include <QTextStream>
#include <algorithm>
#include <iostream>
#include <vector>

namespace {
bool expect(bool value, const char* text) {
    if (!value) std::cerr << "FAIL: " << text << '\n';
    return value;
}
void waitMs(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}
T_RAW_CAN_Frame lighting(int mode) {
    T_RAW_CAN_Frame frame;
    frame.bus = 2; frame.can_id = 0x305; frame.dlc = 6;
    frame.data[2] = static_cast<std::uint8_t>(mode);
    return frame;
}
void flush(CorsaV28Decoder& decoder) {
    QMetaObject::invokeMethod(&decoder, "flush", Qt::DirectConnection);
}
bool replay(const QString& path, const QString& expected) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    struct Row { quint64 time; T_RAW_CAN_Frame frame; };
    std::vector<Row> rows;
    QTextStream stream(&file); stream.readLine();
    while (!stream.atEnd()) {
        const auto cols = stream.readLine().split(',');
        if (cols.size() < 14 || cols[1] != "00000305" || cols[2] != "false"
            || cols[3] != "Rx" || cols[4] != "5" || cols[5] != "6") continue;
        Row row{cols[0].toULongLong(), lighting(0)};
        for (int i=0; i<8; ++i) row.frame.data[i] = cols[6+i].toUInt(nullptr,16);
        rows.push_back(row);
    }
    std::stable_sort(rows.begin(),rows.end(),[](const Row& a,const Row& b){return a.time<b.time;});
    CorsaV28Decoder decoder;
    QStringList states;
    int updates = 0;
    bool consistent = true;
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,[&](const V28CanUpdate& u){
        if (!u.lighting_mode_updated) return;
        ++updates;
        consistent &= u.lighting_mode_available && (!u.low_beam_enabled || u.position_lights_enabled);
        const QString mode = u.low_beam_enabled ? "80" : u.position_lights_enabled ? "40" : "00";
        if (states.isEmpty() || states.last() != mode) states.append(mode);
    });
    for (const auto& row: rows) {decoder.acceptFrame(row.frame);flush(decoder);}
    std::cout << "REPLAY " << path.toStdString() << " frames=" << rows.size()
              << " states=" << states.join(',').toStdString() << '\n';
    return expect(!rows.empty() && updates == static_cast<int>(rows.size())
                  && consistent && states.join(',') == expected, "lighting capture reproduces expected mode sequence");
}
}

int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    VehicleState state;
    VehicleStateBridge bridge(nullptr,&state);
    CorsaV28Decoder decoder;
    V28CanUpdate latest;
    int updates=0;
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,&bridge,&VehicleStateBridge::applyCanUpdate);
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,[&](const V28CanUpdate& u){latest=u;if(u.lighting_mode_updated)++updates;});
    auto feed=[&](const T_RAW_CAN_Frame& f){decoder.acceptFrame(f);flush(decoder);};
    bool ok=true;
    for (int mode : {0x00,0x40,0x80,0xC0}) {
        // Other bits in the same byte must not change the mode field.
        feed(lighting(mode | 0x15));
        const auto values=state.indicators();
        ok &= expect(values.contains("position_lights_enabled") == (mode != 0xC0)
                     && values.contains("low_beam_enabled") == (mode != 0xC0), "C0 immediately becomes unknown");
        if(mode!=0xC0) ok &= expect(values.value("position_lights_enabled").toBool() == (mode!=0)
                                   && values.value("low_beam_enabled").toBool() == (mode==0x80),
                                   "mode80 enables both position and low beam, mode00 confirms OFF");
    }
    feed(lighting(0x80));
    const int before=updates;
    for(int bus:{0,1,3}) {auto f=lighting(0);f.bus=bus;feed(f);}
    for(int flags:{1,2,3,4,128}) {auto f=lighting(0);f.flags=flags;feed(f);}
    for(int dlc=0;dlc<=9;++dlc) {if(dlc==6)continue;auto f=lighting(0);f.dlc=dlc;feed(f);}
    auto wrong=lighting(0);wrong.can_id=0x10305;feed(wrong);
    ok &= expect(updates==before && state.indicators().value("low_beam_enabled").toBool(),
                 "wrong bus, ID, flags and nonexact DLC cannot update lighting");
    state.setIndicator("high_beam_enabled",true,100);
    waitMs(200);feed(lighting(0x80));
    ok &= expect(!state.indicators().contains("high_beam_enabled"), "mode refresh does not prolong high beam");
    waitMs(4500);
    ok &= expect(state.indicators().value("low_beam_enabled").toBool(), "unchanged mode remains fresh before five seconds");
    T_RAW_CAN_Frame column;column.bus=0;column.can_id=0x361;column.dlc=7;feed(column);
    ok &= expect(!latest.lighting_mode_updated, "column snapshot cannot refresh the mode source");
    waitMs(800);
    ok &= expect(!state.indicators().contains("low_beam_enabled")
                 && !state.indicators().contains("position_lights_enabled"), "five seconds without mode samples becomes unknown");
    feed(lighting(0x40));auto delayed=latest;
    delayed.lighting_mode_received_at=std::chrono::steady_clock::now()-std::chrono::milliseconds(5100);
    bridge.applyCanUpdate(delayed);
    ok &= expect(!state.indicators().contains("position_lights_enabled"), "late GUI delivery cannot restart five-second freshness");
    decoder.acceptFrame(lighting(0x80));decoder.invalidateIndicators();state.invalidateIndicators();flush(decoder);
    ok &= expect(state.indicators().isEmpty(), "session reset cancels pending mode and visible samples");
    if((argc-1)%2!=0) return 2;
    for(int i=1;i<argc;i+=2) ok &= replay(app.arguments()[i],app.arguments()[i+1]);
    return ok?0:1;
}
