#pragma once

#include "packet.h"

#include <cstdint>
#include <vector>
#include <string>

namespace CODER
{


T_Packet create_packet(std::uint16_t id,std::uint8_t value);
T_Packet create_packet(std::uint16_t id,std::int32_t value);
T_Packet create_packet(std::uint16_t id,std::uint32_t value);
T_Packet create_packet(std::uint16_t id,std::uint64_t value);
T_Packet create_packet(std::uint16_t id,float value);
T_Packet create_packet(std::uint16_t id,double value);
T_Packet create_packet(std::uint16_t id,const std::string& value);
T_Packet create_packet(std::uint16_t id,const std::vector<std::uint8_t>& value);


//получение обычного значения из разобранного T_Packet
bool read_value(const T_Packet& packet,std::uint8_t& value);
bool read_value(const T_Packet& packet,std::int32_t& value);
bool read_value(const T_Packet& packet,std::uint32_t& value);
bool read_value(const T_Packet& packet,std::uint64_t& value);
bool read_value(const T_Packet& packet,float& value);
bool read_value(const T_Packet& packet,double& value);
bool read_value(const T_Packet& packet,std::string& value);
//////////////////////////////////////////////////////


bool encoder(const T_Packet& packet,std::vector<std::uint8_t>& bytes); //превращает T_Packet в [ID][LENGTH][VALUE]

bool decoder(const std::vector<std::uint8_t>& bytes,T_Packet& packet);// превращает [ID][LENGTH][VALUE] в T_Packet

}
