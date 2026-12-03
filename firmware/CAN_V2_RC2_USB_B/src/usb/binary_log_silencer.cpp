#include "binary_log_silencer.h"

#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
UsbV2::BinaryLogSilencer usbBinaryLogSilencer;
#endif
