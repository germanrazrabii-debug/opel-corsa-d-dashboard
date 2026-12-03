#pragma once

#include <QHostAddress>
#include <QString>
#include <QMetaType>

enum class T_CLIENT
{
    unknown,
    CAN,
    Degurka,
    Multimedia,
    PLANSHET,
    CORE,
    PC
};

Q_DECLARE_METATYPE(T_CLIENT)

namespace CLIENTS
{
T_CLIENT from_address(const QHostAddress& address);
QString name(T_CLIENT client);
bool is_esp32(T_CLIENT client);
}
