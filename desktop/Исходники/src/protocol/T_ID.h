#pragma once

#include <telemetry_ids.h>

#include <cstddef>
#include <cstdint>

namespace ID
{
enum class T_VALUE_TYPE
{
    uint8,
    int32,
    uint32,
    uint64,
    float32,
    float64,
    string,
    binary,
    fixed_binary,
    event
};

struct T_INFO
{
    std::uint16_t id;
    const char* name;
    T_VALUE_TYPE value_type;
};

const T_INFO* info(std::uint16_t id);
const char* name(std::uint16_t id);
bool known(std::uint16_t id);
bool value_size_valid(std::uint16_t id,std::size_t size);
bool is_v3(std::uint16_t id);
bool is_v4(std::uint16_t id);
bool is_cover(std::uint16_t id);
bool is_raw_can(std::uint16_t id);
}
