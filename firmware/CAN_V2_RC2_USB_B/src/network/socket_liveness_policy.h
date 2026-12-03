#pragma once

#include <cerrno>

namespace Network
{
namespace Detail
{
    // Arduino-ESP32 2.0.17 probes WiFiClient with recv(..., 0) and then
    // inspects errno even though a successful zero-length recv does not set
    // it. Classify a real one-byte MSG_PEEK result instead, matching the
    // corrected upstream approach while also treating an orderly FIN as
    // closed according to the socket API contract.
    inline bool socketPeekIndicatesAlive(int receivedBytes, int receiveErrno)
    {
        if (receivedBytes > 0)return true;
        if (receivedBytes == 0)return false;
        return receiveErrno == EAGAIN || receiveErrno == EWOULDBLOCK ||
               receiveErrno == EINTR || receiveErrno == ENOENT;
    }
}
}
