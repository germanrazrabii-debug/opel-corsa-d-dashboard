#pragma once

#include "packet.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Protocol
{
    class StreamParser
    {
    public:
        StreamParser();

        void reset();
        bool append(
            const uint8_t* data,
            size_t length,
            std::vector<Packet>& packets
        );

    private:
        bool extractPackets(std::vector<Packet>& packets);

        uint8_t buffer_[MAX_PACKET_SIZE];
        size_t size_;
    };
}
