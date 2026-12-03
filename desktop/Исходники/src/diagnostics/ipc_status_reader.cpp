#include "ipc_status_reader.h"
#include <QSettings>
#include <QJsonArray>
#include <QFile>
#include <QFileInfo>
#include <algorithm>

namespace IpcRead {
const std::array<Field,27>& fields(){
    static const std::array<Field,27> table={{
        {"charging",3,1,0x02,"verified"},{"oil_level_yellow",3,1,0x04,"source"},
        {"oil_pressure_red",3,1,0x08,"verified"},{"check_engine",3,1,0x10,"verified"},
        {"svs",3,2,0x01,"verified"},{"water_in_fuel",3,2,0x08,"source"},
        {"glow_plug",3,2,0x10,"source"},{"abs",3,2,0x40,"verified"},{"esp",3,2,0x80,"source"},
        {"seat_belt",3,4,0x02,"source"},{"airbag",3,4,0x20,"verified"},
        {"high_beam",3,5,0x04,"verified"},{"fog_front",3,5,0x08,"source"},
        {"fog_rear",3,5,0x10,"source"},{"turn_left",3,5,0x20,"verified"},
        {"turn_right",3,5,0x80,"verified"},{"parking_brake",3,6,0x04,"verified"},
        {"coolant_telltale",3,6,0x80,"source"},{"cruise_control",3,7,0x01,"source"},
        {"park_pilot",3,7,0x08,"source"},{"trailer_turn",3,7,0x10,"source"},
        {"afl",3,7,0x20,"source"},{"low_fuel_lamp",5,3,0x01,"source"},
        {"high_coolant_lamp",5,6,0x01,"source"},
        {"brake_fluid_ok",3,6,0x02,"source",true},
        {"eps_yellow",0,0,0,"unknown"},{"exterior_lighting",0,0,0,"unknown"}
    }};
    return table;
}
Options::Options(){
    for(const auto& f:fields())equipment.insert(f.name,QString::fromLatin1(f.mapping)=="verified");
    for(const auto* name:{"oil_level_yellow","seat_belt","fog_rear","coolant_telltale","high_coolant_lamp","low_fuel_lamp"})equipment[name]=true;
}
Options Options::load(const QString& path){
    Options out;
    const QFileInfo info(path);QFile readable(path);
    if(path.trimmed().isEmpty()||((info.exists()||info.isSymLink())&&(!info.isFile()||!readable.open(QIODevice::ReadOnly)))){
        out.enabled=false;out.error="Unreadable IPC status configuration";return out;
    }
    readable.close();
    QSettings ini(path,QSettings::IniFormat);
    auto boolean=[&](const QString& key,bool fallback){
        if(!ini.contains(key))return fallback;
        const auto value=ini.value(key).toString().trimmed().toLower();
        if(value=="true"||value=="1")return true;
        if(value=="false"||value=="0")return false;
        out.error="Invalid boolean: "+key;return fallback;
    };
    out.enabled=boolean("Polling/enabled",true);out.yield_to_external_tx=boolean("Polling/yield_to_external_tx",true);
    out.exclusive_pause=boolean("Polling/exclusive_pause",false);
    auto integer=[&](const char* key,int fallback,int low,int high){
        if(!ini.contains(key))return fallback;
        bool ok=false;const auto value=ini.value(key).toString().toInt(&ok);
        if(!ok||value<low||value>high){out.error="Invalid interval/TTL: "+QString::fromLatin1(key);return fallback;}return value;
    };
    out.interval_ms=integer("Polling/interval_ms",500,200,10000);
    out.ttl_ms=integer("Polling/ttl_ms",3000,100,10000);
    out.external_quiet_ms=integer("Polling/external_quiet_ms",1000,200,10000);
    out.engine=ini.value("Vehicle/engine","petrol").toString();
    if(out.engine!="petrol"&&out.engine!="diesel"&&out.engine!="unknown"){
        out.error="Invalid engine profile";out.engine="petrol";
    }
    for(const auto& f:fields())out.equipment[f.name]=boolean("Equipment/"+QString::fromLatin1(f.name),out.equipment.value(f.name));
    if(ini.status()!=QSettings::NoError)out.error="Unreadable IPC status configuration";
    out.diagnostic_authority=!out.error.isEmpty()||out.enabled;
    if(!out.error.isEmpty())out.enabled=false;
    return out;
}
QJsonObject json(const Snapshot& s,Clock::time_point now){
    const bool polling_enabled=s.options.enabled&&s.options.error.isEmpty();
    const bool diagnostic_authority=s.options.diagnostic_authority||!s.options.error.isEmpty();
    QJsonObject values,blocks;
    for(int i=0;i<2;++i){const auto& b=s.blocks[i];const auto age=b.received==Clock::time_point{}?-1:std::chrono::duration_cast<std::chrono::milliseconds>(now-b.received).count();
        const bool fresh=polling_enabled&&s.identified&&b.valid&&age>=0&&age<s.options.ttl_ms;
        blocks.insert(i?"05":"03",QJsonObject{{"raw",QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(b.raw.data()),8).toHex())},
            {"age_ms",age<0?QJsonValue():QJsonValue(double(age))},{"fresh",fresh}});
    }
    for(const auto& f:fields()){
        const auto block=blocks.value(f.block==5?"05":"03").toObject();const bool fresh=f.block&&block.value("fresh").toBool();
        const bool raw=f.block&&(s.blocks[f.block==5?1:0].raw[f.byte]&f.mask);
        int remaining=0;if(fresh)remaining=s.options.ttl_ms-int(block.value("age_ms").toDouble());
        values.insert(f.name,QJsonObject{{"active",fresh?QJsonValue(bool(raw!=f.inverted)):QJsonValue()},
            {"raw_bit",fresh?QJsonValue(raw):QJsonValue()},{"enabled",s.options.equipment.value(f.name,false)},
            {"mapping",f.mapping},{"source","ipc2004"},
            {"equipment",s.options.equipment.value(f.name)?"enabled":(QStringList{"afl","esp","eps_yellow","exterior_lighting"}.contains(f.name)?"unconfirmed":"disabled")},
            {"block",f.block?QJsonValue(f.block):QJsonValue()},
            {"byte",f.block?QJsonValue(f.byte):QJsonValue()},{"mask",f.block?QJsonValue(f.mask):QJsonValue()},
            {"age_ms",f.block?block.value("age_ms"):QJsonValue()},{"ttl_ms",remaining}});
    }
    return {{"version",1},{"engine",s.options.engine},{"enabled",polling_enabled},
        {"authority",diagnostic_authority?"diagnostic":"legacy"},{"identified",s.identified},
        {"generation",QString::number(s.generation)},{"revision",QString::number(s.revision)},
        {"observed_id",s.observed_id<0?QJsonValue():QJsonValue(s.observed_id)},
        {"status",!s.options.error.isEmpty()?"configuration_error":!s.options.enabled?"disabled":s.options.exclusive_pause?"exclusive_pause":s.status},
        {"config_error",s.options.error},{"blocks",blocks},{"fields",values}};
}
}

IpcStatusReader::IpcStatusReader(CAN_TX_Broker* broker,IpcRead::Options options,QObject* parent):QObject(parent),broker_(broker){
    state_.options=std::move(options);timer_.setParent(this);timer_.setSingleShot(true);timer_.setTimerType(Qt::PreciseTimer);
    if(!state_.options.error.isEmpty()){state_.options.enabled=false;state_.options.diagnostic_authority=true;}
    connect(&timer_,&QTimer::timeout,this,&IpcStatusReader::step);
}
void IpcStatusReader::publish(){++state_.revision;emit changed(state_);}
void IpcStatusReader::start(){running_=true;next_=now_()+std::chrono::milliseconds(state_.options.interval_ms);publish();timer_.start(state_.options.interval_ms);}
void IpcStatusReader::stop(){
    running_=false;timer_.stop();broker_->cancel_client(DiagnosticSource::IpcRead,state_.generation);
    ++state_.generation;state_.identified=false;state_.authorized=false;state_.blocks={};state_.status="stopped";publish();
}
void IpcStatusReader::authorize(quint8 mask){
    if(!(mask&4))return;
    invalidate(4);state_.authorized=true;session_start_=now_();next_=session_start_+std::chrono::milliseconds(state_.options.interval_ms);
    state_.status="await_identity";publish();
    if(running_)timer_.start(state_.options.interval_ms);
}
void IpcStatusReader::invalidate(quint8 mask){
    if(!(mask&4))return;
    broker_->cancel_client(DiagnosticSource::IpcRead,state_.generation);++state_.generation;
    state_.identified=false;state_.authorized=false;state_.observed_id=-1;state_.blocks={};state_.status="no_session";
    identity_requested_=unsupported_=false;next_block_=3;publish();
}
void IpcStatusReader::setCapabilities(quint8 mask){caps_=mask;}
void IpcStatusReader::observeTx(const DiagnosticTxEvent& e){
    if(!state_.options.yield_to_external_tx||e.phase!=0||e.tx.source==DiagnosticSource::IpcRead||e.tx.request.bus==0)return;
    quiet_until_=now_()+std::chrono::milliseconds(state_.options.external_quiet_ms);
    broker_->cancel_queued(DiagnosticSource::IpcRead,state_.generation,"yielded_to_external_tx");
}
void IpcStatusReader::step(){
    if(!running_)return;
    const auto now=now_();
    if(now>=next_){
        next_=now+std::chrono::milliseconds(state_.options.interval_ms);
        if(state_.options.enabled&&state_.authorized&&(caps_&4)&&!unsupported_
            &&!state_.options.exclusive_pause&&now>=quiet_until_){
            QByteArray data;
            if(!state_.identified){
                // Scheduled new identity reads, never immediate retry/replay.
                if(!identity_requested_||now-identity_sent_>=std::chrono::milliseconds(std::max(1000,state_.options.interval_ms))){
                    data=QByteArray::fromHex("021A9AAAAAAAAAAA");
                    const bool previous=identity_requested_;const auto previous_time=identity_sent_;
                    identity_requested_=true;identity_sent_=now;
                    ++token_;
                    if(!broker_->submit(DiagnosticSource::IpcRead,token_,2,0,0x255,data,8,state_.generation,token_)){
                        identity_requested_=previous;identity_sent_=previous_time;
                    }
                }
            }else{
                data=QByteArray::fromHex(next_block_==3?"03AA0103AAAAAAAA":"03AA0105AAAAAAAA");next_block_=next_block_==3?5:3;
                ++token_;broker_->submit(DiagnosticSource::IpcRead,token_,2,0,0x255,data,8,state_.generation,token_);
            }
        }
    }
    const auto wait=std::chrono::ceil<std::chrono::milliseconds>(next_-now_()).count();
    timer_.start(int(std::max<qint64>(1,wait)));
}
void IpcStatusReader::acceptFrame(const T_RAW_CAN_Frame& f){
    const auto now=now_();
    if(!running_||!state_.options.enabled||!state_.authorized||f.bus!=2||f.flags!=0||f.received_at==IpcRead::Clock::time_point{}
        ||f.received_at<session_start_||f.received_at>now||f.dlc==0||f.dlc>8)return;
    if(f.can_id==0x655){
        if(unsupported_||!identity_requested_||f.dlc<3||f.data[0]!=4||f.data[1]!=0x5A||f.data[2]!=0x9A)return;
        if(state_.identified&&f.dlc==8&&f.data[3]==0x20&&f.data[4]==4)return;
        state_.identified=f.dlc==8&&f.data[3]==0x20&&f.data[4]==0x04;
        state_.observed_id=f.dlc==8?(f.data[3]<<8)|f.data[4]:-1;
        identity_received_=f.received_at;unsupported_=f.dlc==8&&!state_.identified;state_.blocks={};state_.status=state_.identified?"reading":unsupported_?"unsupported_ipc":"invalid_identity";publish();return;
    }
    if(f.can_id!=0x555||!state_.identified||f.received_at<identity_received_||(f.data[0]!=3&&f.data[0]!=5))return;
    auto& block=state_.blocks[f.data[0]==5?1:0];if(f.received_at<block.received)return;
    block.raw=f.data;block.received=f.received_at;block.valid=f.dlc==8;publish();
}
