#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace Can
{
    // Publishes one current-state snapshot for each bus and each established
    // TCP generation.  Tracking buses independently prevents a successful
    // enqueue from being repeated when another bus temporarily cannot enqueue
    // its snapshot.
    template<std::size_t BusCount>
    class LifecyclePublicationGate
    {
    public:
        bool needed(
            std::size_t bus,
            bool connected,
            std::uint32_t generation) const
        {
            if (bus >= BusCount || !connected || generation == 0 ||
                generation == lastPublishedGeneration_[bus])
                return false;
            return true;
        }

        void markPublished(std::size_t bus,std::uint32_t generation)
        {
            if (bus < BusCount && generation != 0)
                lastPublishedGeneration_[bus] = generation;
        }

        std::uint32_t lastPublishedGeneration(std::size_t bus) const
        {
            return bus < BusCount ? lastPublishedGeneration_[bus] : 0;
        }

    private:
        std::array<std::uint32_t,BusCount> lastPublishedGeneration_{};
    };
}
