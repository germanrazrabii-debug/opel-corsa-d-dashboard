#include "device_registry.h"

namespace
{
constexpr quint32 IP_CAN        = 0xC0A8016E; // 192.168.1.110
constexpr quint32 IP_DEGURKA    = 0xC0A8016F; // 192.168.1.111
constexpr quint32 IP_MULTIMEDIA = 0xC0A80170; // 192.168.1.112
constexpr quint32 IP_PLANSHET   = 0xC0A80165; // 192.168.1.101
constexpr quint32 IP_CORE       = 0xC0A80169; // 192.168.1.105
constexpr quint32 IP_PC         = 0xC0A80195; // 192.168.1.149
}

T_CLIENT CLIENTS::from_address(const QHostAddress& address)
{
    bool ok = false;
    const quint32 ip = address.toIPv4Address(&ok);

    if (!ok)return T_CLIENT::unknown;

    switch (ip)
    {
    case IP_CAN:        return T_CLIENT::CAN;
    case IP_DEGURKA:    return T_CLIENT::Degurka;
    case IP_MULTIMEDIA: return T_CLIENT::Multimedia;
    case IP_PLANSHET:   return T_CLIENT::PLANSHET;
    case IP_CORE:       return T_CLIENT::CORE;
    case IP_PC:         return T_CLIENT::PC;
    default:            return T_CLIENT::unknown;
    }
}

QString CLIENTS::name(T_CLIENT client)
{
    switch (client)
    {
    case T_CLIENT::CAN:        return QStringLiteral("CAN");
    case T_CLIENT::Degurka:    return QStringLiteral("Degurka");
    case T_CLIENT::Multimedia: return QStringLiteral("Multimedia");
    case T_CLIENT::PLANSHET:   return QStringLiteral("PLANSHET");
    case T_CLIENT::CORE:       return QStringLiteral("CORE");
    case T_CLIENT::PC:         return QStringLiteral("PC");
    default:                   return QStringLiteral("UNKNOWN");
    }
}

bool CLIENTS::is_esp32(T_CLIENT client)
{
    return client == T_CLIENT::CAN ||
           client == T_CLIENT::Degurka ||
           client == T_CLIENT::Multimedia;
}
