#include "final/corsa_v28_decoder.h"
#include "final/vehicle_state_bridge.h"
#include "final/frontend_ipc.h"
#include "final/presentation_clock.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <iostream>

bool check(bool ok, const char* message) {
    if (!ok) std::cerr << "FAIL: " << message << '\n';
    return ok;
}
T_RAW_CAN_Frame frame(int mode, int bus=0, int dlc=7, int flags=0) {
    T_RAW_CAN_Frame value; value.can_id=0x361; value.bus=bus; value.dlc=dlc; value.flags=flags;
    value.data[0]=mode<<5; value.received_at=std::chrono::steady_clock::now(); return value;
}
T_RAW_CAN_Frame rpmFrame(bool running) {
    T_RAW_CAN_Frame value;value.can_id=0x0C9;value.bus=0;value.dlc=8;
    value.data=running ? std::array<std::uint8_t,8>{0,0x15,0x80,0,0,0,0,0} : std::array<std::uint8_t,8>{};
    value.received_at=std::chrono::steady_clock::now();return value;
}
void flush(CorsaV28Decoder& decoder) { QMetaObject::invokeMethod(&decoder,"flush",Qt::DirectConnection); }
int main(int argc, char** argv) {
    QCoreApplication app(argc,argv); bool ok=true;
    CorsaV28Decoder decoder; VehicleState state; VehicleStateBridge bridge(nullptr,&state);
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,&bridge,&VehicleStateBridge::enqueueCanUpdate);
    auto drain=[&]{QCoreApplication::processEvents();};
    decoder.acceptFrame(frame(0));decoder.acceptFrame(frame(1));decoder.acceptFrame(frame(0));flush(decoder);drain();
    auto request=FrontendIpc::snapshot(state).value("turn_request").toObject();
    auto events=request.value("events").toArray();
    ok &= check(events.size()==3 && events[0].toObject()["mode"]==0 && events[1].toObject()["mode"]==1 && events[2].toObject()["mode"]==0,
                "decoder coalescing preserves neutral/soft/release");
    if (events.isEmpty()) return 1;
    const QJsonValue sequence=events.last().toObject().value("seq");
    for(int i=0;i<10;++i)decoder.acceptFrame(frame(0));flush(decoder);drain();
    request=FrontendIpc::snapshot(state)["turn_request"].toObject();
    ok &= check(request["events"].toArray().last().toObject()["seq"]==sequence,"periodic held/neutral does not retrigger");
    decoder.acceptFrame(frame(2));flush(decoder);decoder.acceptFrame(frame(0));flush(decoder);drain();
    events=FrontendIpc::snapshot(state)["turn_request"].toObject()["events"].toArray();
    ok &= check(events.size()==5 && events[3].toObject()["mode"]==2 && events[4].toObject()["mode"]==0,"GUI bridge coalescing preserves edges");
    const int before=events.size();
    for(int bus:{1,2,3})decoder.acceptFrame(frame(1,bus));
    for(int dlc:{0,6,8})decoder.acceptFrame(frame(1,0,dlc));
    for(int flags:{1,2,4})decoder.acceptFrame(frame(1,0,7,flags));
    flush(decoder);drain();
    ok &= check(state.turnRequest().events.size()==before,"wrong bus flags DLC cannot enter journal");
    for(int i=0;i<80;++i){decoder.acceptFrame(frame(i%5));flush(decoder);}drain();
    ok &= check(state.turnRequest().events.size()==TurnRequest::MAX_EVENTS,"journal stays bounded under blocked GUI");
    decoder.acceptFrame(frame(1));flush(decoder);
    decoder.invalidateSources(1);bridge.enqueueSourceInvalidation(1);drain();
    request=FrontendIpc::snapshot(state)["turn_request"].toObject();
    ok &= check(request["generation"]==1 && request["events"].toArray().isEmpty() && request["ttl_ms"]==0,"reset clears pending and stored request");
    decoder.acceptFrame(frame(0));decoder.acceptFrame(frame(1));decoder.acceptFrame(frame(0));flush(decoder);drain();
    request=FrontendIpc::snapshot(state)["turn_request"].toObject();
    ok &= check(request["generation"]==1 && request["events"].toArray().size()==3,"new source generation admits fresh events");
    auto old=state.turnRequest();old.generation=0;old.mode=2;old.received_at=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    state.applyTurnRequest(old);
    ok &= check(state.turnRequest().mode==0,"stale generation cannot repopulate request");
    auto delayed=frame(1);delayed.received_at-=std::chrono::milliseconds(700);decoder.acceptFrame(delayed);flush(decoder);drain();
    request=FrontendIpc::snapshot(state)["turn_request"].toObject();
    ok &= check(request["mode"]==0,"older queued request cannot replace newer state");
    {
        CorsaV28Decoder rpm_decoder;VehicleState rpm_state;VehicleStateBridge rpm_bridge(nullptr,&rpm_state);
        QObject::connect(&rpm_decoder,&CorsaV28Decoder::updateReady,&rpm_bridge,&VehicleStateBridge::enqueueCanUpdate);
        rpm_decoder.acceptFrame(rpmFrame(true));rpm_decoder.acceptFrame(rpmFrame(false));flush(rpm_decoder);drain();
        const double first=rpm_state.lastRunningMs();
        ok &= check(rpm_state.rpm()==0 && first>0 && first<=PresentationClock::nowMs(),"high then low in decoder window preserves original running proof");
        const double serial=FrontendIpc::snapshot(rpm_state)["engine_activity"].toObject()["last_running_ms"].toDouble();
        ok &= check(serial==first && FrontendIpc::snapshot(rpm_state)["engine_activity"].toObject()["last_running_ms"].toDouble()==first,"repeated snapshots cannot manufacture new activity");
        rpm_decoder.acceptFrame(rpmFrame(true));flush(rpm_decoder);
        rpm_decoder.acceptFrame(rpmFrame(false));flush(rpm_decoder);drain();
        ok &= check(rpm_state.rpm()==0 && rpm_state.lastRunningMs()>first,"GUI bridge coalescing also retains high then low proof");
        const double before_invalid=rpm_state.lastRunningMs();
        auto invalid=rpmFrame(true);invalid.flags=1;rpm_decoder.acceptFrame(invalid);
        invalid=rpmFrame(true);invalid.bus=1;rpm_decoder.acceptFrame(invalid);
        invalid=rpmFrame(true);invalid.dlc=7;rpm_decoder.acceptFrame(invalid);
        invalid=rpmFrame(true);invalid.data={3,0xFF,0xFF,0,0,0,0,0};rpm_decoder.acceptFrame(invalid);
        flush(rpm_decoder);drain();
        ok &= check(rpm_state.lastRunningMs()==before_invalid,"invalid RPM cannot fabricate running activity");
        rpm_decoder.acceptFrame(rpmFrame(true));flush(rpm_decoder);
        rpm_decoder.invalidateSources(1);rpm_bridge.enqueueSourceInvalidation(1);drain();
        ok &= check(!rpm_state.rpmAvailable() && rpm_state.lastRunningMs()>before_invalid,"bridge high then USB loss retains historical proof while gauge becomes unknown");
        const double before_decoder_reset=rpm_state.lastRunningMs();
        rpm_decoder.acceptFrame(rpmFrame(true));
        rpm_decoder.invalidateSources(1);rpm_bridge.enqueueSourceInvalidation(1);
        flush(rpm_decoder);drain();
        ok &= check(!rpm_state.rpmAvailable() && rpm_state.lastRunningMs()>before_decoder_reset,"decoder high then USB loss before flush retains accepted historical proof");
        const double before_state_reset=rpm_state.lastRunningMs();
        rpm_state.invalidateSources(1);
        ok &= check(FrontendIpc::snapshot(rpm_state)["engine_activity"].toObject()["last_running_ms"].toDouble()==before_state_reset,"historical activity survives repeated source invalidations without renewal");
    }
    std::cout << "turn-request and engine-activity provenance regression " << (ok?"PASS":"FAIL") << '\n';
    return ok?0:1;
}
