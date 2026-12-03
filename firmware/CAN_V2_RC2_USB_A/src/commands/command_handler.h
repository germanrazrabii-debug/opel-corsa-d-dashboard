#pragma once

#include "protocol/packet.h"

namespace Can { class Service; }

namespace Commands
{
    // Возвращает false для неизвестной или повреждённой команды.
    bool handlePacket(
        const Protocol::Packet& packet,
        Can::Service& canService,
        std::uint32_t sessionGeneration);
}
