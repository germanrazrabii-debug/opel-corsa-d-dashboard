#pragma once

#include <Arduino.h>

#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
namespace UsbV2
{
class BinaryLogSilencer
{
public:
    void begin(unsigned long) {}
    void flush() {}
    template<typename... Args> void printf(const char*,Args...) {}
    template<typename... Args> void println(const Args&...) {}
};
}
extern UsbV2::BinaryLogSilencer usbBinaryLogSilencer;
#define Serial usbBinaryLogSilencer
#endif
