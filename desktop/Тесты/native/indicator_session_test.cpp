#include <QtCore>
#include <QtNetwork>
#include <QSerialPort>
#include <array>
#define private public
#include "usb/usb_device_manager.h"
#undef private
#include "final/vehicle_state_bridge.h"
#include <iostream>

namespace {
bool expect(bool ok,const char* message) {
    if(!ok)std::cerr << "FAIL: " << message << '\n';
    return ok;
}
void fakePort(UsbDeviceManager& manager,const QString& port) {
    auto* device=new UsbDeviceManager::Device;
    device->thread=new QThread;
    device->worker=new UsbSerialWorker(port); // Constructor does not open COM.
    manager.devices_.insert(port,device);
}
usbv2::Hello hello(bool a) {
    usbv2::Hello h;
    h.role=a?usbv2::Role::CanHigh:usbv2::Role::CanMulti;
    h.hardwareId=a?44785001633520ULL:84461904674736ULL;
    h.bootEpoch=10;h.sessionToken=20;
    h.availableBusMask=a?1:6;h.busCount=a?1:2;
    if(a)h.buses[0]={0,500000};
    else {h.buses[0]={1,95238};h.buses[1]={2,33333};}
    return h;
}
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    UsbDeviceManager manager;
    fakePort(manager,"OFFLINE_A");fakePort(manager,"OFFLINE_B");
    VehicleState state;
    VehicleStateBridge bridge(nullptr,&state);
    CorsaV28Decoder decoder;
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,&bridge,&VehicleStateBridge::applyCanUpdate,Qt::QueuedConnection);
    QObject::connect(&manager,&UsbDeviceManager::sessionInvalidated,&decoder,&CorsaV28Decoder::invalidateIndicators,Qt::DirectConnection);
    QObject::connect(&manager,&UsbDeviceManager::sessionInvalidated,&state,&VehicleState::invalidateIndicators,Qt::QueuedConnection);
    QObject::connect(&manager,&UsbDeviceManager::sessionInvalidated,&decoder,&CorsaV28Decoder::invalidateSpeed,Qt::DirectConnection);
    QObject::connect(&manager,&UsbDeviceManager::sessionInvalidated,&state,&VehicleState::invalidateSpeed,Qt::QueuedConnection);
    QList<quint8> masks;
    QObject::connect(&manager,&UsbDeviceManager::sessionInvalidated,[&](quint8 mask){masks.append(mask);});
    manager.onHello("OFFLINE_A",hello(true));manager.onHello("OFFLINE_B",hello(false));
    T_RAW_CAN_Frame a;a.bus=0;a.can_id=0x361;a.dlc=7;a.data[0]=0x60;a.data[4]=0x80;
    T_RAW_CAN_Frame b;b.bus=2;b.can_id=0x305;b.dlc=6;b.data[2]=0x80;
    T_RAW_CAN_Frame speed;speed.bus=0;speed.can_id=0x3E9;speed.dlc=8;speed.data={0x19,0x48,0,0,0x19,0x3B,0,0};
    auto drain=[&]{QMetaObject::invokeMethod(&decoder,"flush",Qt::DirectConnection);QCoreApplication::processEvents();};
    decoder.acceptFrame(a);decoder.acceptFrame(b);drain();
    decoder.acceptFrame(speed);drain();
    bool ok=expect(masks.isEmpty() && state.indicators().size()==5,"initial HELLO does not invalidate another board");
    decoder.acceptFrame(a);decoder.acceptFrame(b);decoder.acceptFrame(speed);
    manager.invalidatePortSession("OFFLINE_A","USB port closed");drain();
    ok &= expect(!state.speedAvailable() && masks==QList<quint8>{1} && !state.indicators().contains("high_beam_enabled")
                 && !state.indicators().contains("left_turn_signal")
                 && state.indicators().value("low_beam_enabled").toBool(),
                 "A loss immediately clears only CAN0 and cancels its pending sample");
    manager.invalidatePortSession("OFFLINE_A","duplicate close");
    ok &= expect(masks.size()==1,"unauthorized/repeated close emits no invalidation");
    manager.onHello("OFFLINE_A",hello(true));decoder.acceptFrame(a);drain();
    decoder.acceptFrame(speed);drain();
    decoder.acceptFrame(a);decoder.acceptFrame(b);
    auto rejected=hello(false);rejected.hardwareId=1;
    manager.onHello("OFFLINE_B",rejected);drain();
    ok &= expect(state.speedAvailable() && masks==QList<quint8>({1,6}) && state.indicators().value("high_beam_enabled").toBool()
                 && state.indicators().value("left_turn_signal").toBool()
                 && !state.indicators().contains("low_beam_enabled"),
                 "B identity rejection immediately clears only CAN2 and prevents pending revival");
    manager.onHello("OFFLINE_B",hello(false));decoder.acceptFrame(b);drain();
    manager.removePort("OFFLINE_B");QCoreApplication::processEvents();
    ok &= expect(!state.indicators().contains("position_lights_enabled")
                 && state.indicators().contains("high_beam_enabled"),"B disappearance leaves A state intact");
    decoder.acceptFrame(a);drain();
    // A queued pre-reset update must be followed by invalidation in GUI order.
    decoder.acceptFrame(a);decoder.acceptFrame(speed);QMetaObject::invokeMethod(&decoder,"flush",Qt::DirectConnection);
    auto replacement=hello(true);replacement.bootEpoch=11;
    manager.onHello("OFFLINE_A",replacement);QCoreApplication::processEvents();
    ok &= expect(state.indicators().isEmpty() && !state.speedAvailable(),"session replacement invalidates an already queued old update");
    return ok?0:1;
}
