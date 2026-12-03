#include "final/vehicle_state_bridge.h"
#include <QCoreApplication>
#include <QFile>
#include <QTextStream>
#include <algorithm>
#include <iostream>
#include <vector>

struct Source {const char* key;int bus;int id;int dlc;int byte;int mask;int ttl;int cycles;};
const Source SOURCES[]={{"driver_door_open",2,0x230,7,2,0x40,5000,2},
    {"reverse_enabled",1,0x4E8,7,6,4,1000,3},{"hazard_enabled",2,0x260,3,0,0x1F,3000,3}};
bool check(bool value,const char* message){if(!value)std::cerr<<"FAIL: "<<message<<'\n';return value;}
void flush(CorsaV28Decoder& decoder){QMetaObject::invokeMethod(&decoder,"flush",Qt::DirectConnection);}
T_RAW_CAN_Frame frame(const Source& s,bool active){T_RAW_CAN_Frame f;f.bus=s.bus;f.can_id=s.id;f.dlc=s.dlc;f.data[s.byte]=active?s.mask:0;return f;}
bool replay(const Source& s,const QString& path){
    QFile file(path);if(!file.open(QIODevice::ReadOnly|QIODevice::Text))return false;
    QTextStream input(&file);input.readLine();
    struct Row {quint64 time;T_RAW_CAN_Frame frame;};std::vector<Row> rows;
    while(!input.atEnd()){
        const auto c=input.readLine().split(',');if(c.size()<14)continue;
        if(c[1].toUInt(nullptr,16)!=static_cast<uint>(s.id)||c[2]!="false"||c[3]!="Rx"||c[4].toInt()!=s.bus||c[5].toInt()!=s.dlc)continue;
        auto f=frame(s,false);for(int i=0;i<s.dlc;++i)f.data[i]=c[6+i].toUInt(nullptr,16);
        rows.push_back({c[0].toULongLong(),f});
    }
    std::stable_sort(rows.begin(),rows.end(),[](const Row&a,const Row&b){return a.time<b.time;});
    CorsaV28Decoder decoder;int updates=0,rises=0,falls=0;bool previous=false;
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,[&](const V28CanUpdate& u){
        if(!u.extra_indicators.contains(s.key))return;
        const auto sample=u.extra_indicators.value(s.key);++updates;
        if(!sample.available)return;
        if(sample.value&&!previous)++rises;if(!sample.value&&previous)++falls;previous=sample.value;
    });
    for(const auto& row:rows){decoder.acceptFrame(row.frame);flush(decoder);}
    std::cout<<s.key<<" frames="<<rows.size()<<" updates="<<updates<<" rises="<<rises<<" falls="<<falls<<'\n';
    return check(!rows.empty()&&updates==static_cast<int>(rows.size())&&rises==s.cycles&&falls==s.cycles,"isolated recording reproduces complete cycles");
}
int main(int argc,char**argv){
    QCoreApplication app(argc,argv);bool ok=true;
    for(const auto& s:SOURCES){
        CorsaV28Decoder decoder;VehicleState state;VehicleStateBridge bridge(nullptr,&state);V28CanUpdate latest;int updates=0;
        QObject::connect(&decoder,&CorsaV28Decoder::updateReady,&bridge,&VehicleStateBridge::applyCanUpdate);
        QObject::connect(&decoder,&CorsaV28Decoder::updateReady,[&](const V28CanUpdate&u){latest=u;updates+=u.extra_indicators.contains(s.key);});
        auto feed=[&](const T_RAW_CAN_Frame& f){decoder.acceptFrame(f);flush(decoder);};
        feed(frame(s,true));
        ok &= check(state.indicators().value(s.key).toBool()&&state.indicatorRemainingMs(s.key)<=s.ttl,"strict source activates mapped indicator with source TTL");
        const int before=updates;
        for(int bus:{0,1,2,3}){if(bus==s.bus)continue;auto f=frame(s,false);f.bus=bus;feed(f);}
        for(int flags:{1,2,3,4,128}){auto f=frame(s,false);f.flags=flags;feed(f);}
        for(int dlc=0;dlc<=9;++dlc){if(dlc==s.dlc)continue;auto f=frame(s,false);f.dlc=dlc;feed(f);}
        auto wrong=frame(s,false);wrong.can_id+=0x10000;feed(wrong);
        ok &= check(updates==before&&state.indicators().value(s.key).toBool(),"wrong bus/full ID/flags/DLC cannot update source");
        feed(frame(s,true));auto delayed=latest;
        delayed.extra_indicators[s.key].received_at=std::chrono::steady_clock::now()-std::chrono::milliseconds(s.ttl+100);
        bridge.applyCanUpdate(delayed);
        ok &= check(!state.indicators().contains(s.key),"stale queued sample becomes unknown");
        decoder.acceptFrame(frame(s,true));decoder.invalidateSources(1U<<s.bus);state.invalidateSources(1U<<s.bus);flush(decoder);
        ok &= check(!state.indicators().contains(s.key),"source session loss cancels pending revival");
        feed(frame(s,false));ok &= check(state.indicators().contains(s.key)&&!state.indicators().value(s.key).toBool(),"confirmed OFF is known, not missing");
        if(s.id==0x260){for(int byte:{0x5F,0x7F}){auto f=frame(s,true);f.data[0]=byte;feed(f);ok &= check(!state.indicators().contains(s.key),"reserved hazard code is unknown");}}
    }
    if(argc!=1&&argc!=4)return 2;
    if(argc==4)for(int i=0;i<3;++i)ok &= replay(SOURCES[i],app.arguments()[i+1]);
    return ok?0:1;
}
