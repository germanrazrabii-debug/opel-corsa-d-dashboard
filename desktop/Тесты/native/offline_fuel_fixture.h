#pragma once
#include <QtCore>
#include <QtNetwork>
#include <QSerialPort>
#include <array>
#define private public
#include "usb/usb_device_manager.h"
#undef private
#include "can/can_stream_service.h"
#include "final/vehicle_state_bridge.h"

// No discovery/start() and no COM handle: only the real wire parser and RX path.
struct OfflineFuelFixture {
    BOUNDED_Ring<T_STORED_CAN_Frame> ring{64};
    UsbDeviceManager manager;
    CAN_Stream_Service stream{&ring};
    VehicleState state;
    VehicleStateBridge bridge{nullptr,&state};
    CorsaV28Decoder decoder;
    std::array<quint16,3> sequences{};
    OfflineFuelFixture() {
        for(const auto& port : {QString("OFFLINE_A"),QString("OFFLINE_B")}) {
            auto* d=new UsbDeviceManager::Device;
            d->thread=new QThread;d->worker=new UsbSerialWorker(port);
            manager.devices_.insert(port,d);
            manager.attachRx(d,port);
        }
        QObject::connect(&manager,&UsbDeviceManager::frameReceived,&stream,&CAN_Stream_Service::accept_usb_frame);
        QObject::connect(&stream,&CAN_Stream_Service::frame_received,&decoder,&CorsaV28Decoder::acceptFrame);
        QObject::connect(&decoder,&CorsaV28Decoder::updateReady,&bridge,&VehicleStateBridge::enqueueCanUpdate,Qt::DirectConnection);
        QObject::connect(&manager,&UsbDeviceManager::sessionInvalidated,&decoder,&CorsaV28Decoder::invalidateSources,Qt::DirectConnection);
        QObject::connect(&manager,&UsbDeviceManager::sessionInvalidated,&bridge,&VehicleStateBridge::enqueueSourceInvalidation,Qt::DirectConnection);
        hello(true);hello(false);drain();
    }
    void hello(bool a,quint64 epoch=10) {
        usbv2::Hello h;h.role=a?usbv2::Role::CanHigh:usbv2::Role::CanMulti;
        h.hardwareId=a?44785001633520ULL:84461904674736ULL;
        h.bootEpoch=epoch;h.sessionToken=20;h.availableBusMask=a?1:6;h.busCount=a?1:2;
        if(a)h.buses[0]={0,500000};else {h.buses[0]={1,95238};h.buses[1]={2,33333};}
        auto* worker=manager.devices_.value(a?"OFFLINE_A":"OFFLINE_B")->worker;
        emit worker->helloReceived(a?"OFFLINE_A":"OFFLINE_B",h);
    }
    void lose(bool a) { auto port=a?QString("OFFLINE_A"):QString("OFFLINE_B");emit manager.devices_.value(port)->worker->closed(port); }
    bool frame(int bus,quint32 id,int dlc,std::array<std::uint8_t,8> data,int flags=0) {
        usbv2::CanRx tx;tx.bus=bus;tx.role=bus==0?usbv2::Role::CanHigh:usbv2::Role::CanMulti;
        tx.sequence=++sequences[bus];tx.deltaTimeMs=100;
        tx.raw.id=id;tx.raw.dlc=dlc;tx.raw.flags=flags;tx.raw.data=data;
        std::array<std::uint8_t,usbv2::kCanRxSize> wire;
        if(!usbv2::encodeCanRx(tx,wire))return false;
        usbv2::CanRxParser parser(tx.role);usbv2::CanRx rx;bool accepted=false;
        for(auto byte:wire)if(parser.feed(byte,0,rx))accepted=true;
        if(accepted){auto port=bus==0?QString("OFFLINE_A"):QString("OFFLINE_B");emit manager.devices_.value(port)->worker->frameReceived(port,rx);}
        return accepted;
    }
    void hs(int raw,int flag=0x80) { frame(0,0x460,5,{0xFF,0xC6,static_cast<quint8>(flag),static_cast<quint8>(raw),0}); }
    void sw(int raw,int flag=1) { frame(2,0x191,3,{static_cast<quint8>(flag),static_cast<quint8>(raw>>8),static_cast<quint8>(raw)}); }
    void drain() {
        QCoreApplication::sendPostedEvents(&manager,QEvent::MetaCall);
        QMetaObject::invokeMethod(&decoder,"flush",Qt::DirectConnection);
        QCoreApplication::sendPostedEvents(&bridge,QEvent::MetaCall);
        QCoreApplication::processEvents();
    }
};
