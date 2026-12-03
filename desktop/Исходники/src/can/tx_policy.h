#pragma once
#include <can_protocol.h>
#include <QString>

namespace AppTx {
enum class UsbCode : quint8 { Sent=0,InvalidRequest=1,Unauthorized=2,NotWhitelisted=3,UnsupportedBus=4,ControllerRejected=5,Backpressured=6,DeliveryUnknown=7 };
enum class Outcome : quint8 { Pending=0,Sent=1,NotSent=2,Unknown=3,Failed=4 };
inline bool busValid(quint8 bus){return bus<3;}
inline int deviceIndex(quint8 bus){return bus==0?0:1;}
inline Outcome usbOutcome(quint8 code){
    switch(code){case 0:return Outcome::Sent;case 1:case 2:case 3:case 4:case 6:return Outcome::NotSent;case 5:return Outcome::Failed;default:return Outcome::Unknown;}
}
inline QString usbReason(quint8 code){
    static const char* names[]={"sent","invalid_request","unauthorized","not_whitelisted","unsupported_bus","controller_rejected","backpressured","delivery_unknown"};
    return code<8?QString::fromLatin1(names[code]):QStringLiteral("unknown_usb_code");
}
}
