#pragma once

#include "packet.h"

#include <QString>

namespace PACKET_LOG
{
bool value_to_text(const T_Packet& packet,QString& text);

// Расшифровывает пакет и выводит понятную строку в консоль
void print(const QString& source,const T_Packet& packet);
}
