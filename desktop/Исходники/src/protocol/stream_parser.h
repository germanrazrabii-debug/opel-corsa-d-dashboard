#pragma once

#include "packet.h"

#include <QByteArray>
#include <QString>

#include <vector>

namespace PACKET_STREAM
{
    // Извлекает все полные пакеты, а неполный хвост оставляет в buffer.
    // false означает повреждённый ID/LENGTH или невозможность декодирования.
    bool extract(
        QByteArray& buffer,
        std::vector<T_Packet>& packets,
        QString& error);
}
