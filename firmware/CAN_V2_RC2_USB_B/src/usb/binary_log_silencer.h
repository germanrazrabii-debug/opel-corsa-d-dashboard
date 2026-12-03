#pragma once

// Forced only into the binary USB build after Arduino.h has declared the
// hardware Serial object.  All ordinary firmware diagnostics become no-ops so
// they cannot corrupt the A6/A7 V2 stream. usb_raw_transport.cpp undefines the
// macro locally because it is the sole owner of the physical UART.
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
