#pragma once

#include "mcp2515_driver.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Can
{
    template<std::size_t Capacity>
    class TxDeduplicator
    {
    public:
        static_assert(Capacity > 0,"TX deduplication cache must not be empty");

        enum class Action : std::uint8_t
        {
            RESERVED,
            DUPLICATE_PENDING,
            REPLAY_COMPLETED,
            CONFLICT,
            FULL
        };

        struct Decision
        {
            Action action = Action::FULL;
            std::size_t index = Capacity;
            TxOutcome replayOutcome;
        };

        Decision accept(const TxRequest& request)
        {
            const std::size_t existing = find(request.requestId);
            if (existing != Capacity)
            {
                Entry& entry = entries_[existing];
                entry.age = nextAge();
                if (!sameFrame(entry.frame,request.frame))
                    return {Action::CONFLICT,existing,{}};

                entry.replyGeneration = request.sessionGeneration;
                if (entry.pending)
                    return {Action::DUPLICATE_PENDING,existing,{}};
                return {
                    Action::REPLAY_COMPLETED,
                    existing,
                    entry.outcome
                };
            }

            const std::size_t available = allocate();
            if (available == Capacity)return {Action::FULL,Capacity,{}};

            Entry& entry = entries_[available];
            entry = Entry();
            entry.used = true;
            entry.pending = true;
            entry.requestId = request.requestId;
            entry.frame = request.frame;
            entry.replyGeneration = request.sessionGeneration;
            entry.age = nextAge();
            return {Action::RESERVED,available,{}};
        }

        void completeAt(std::size_t index,const TxOutcome& outcome)
        {
            if (index >= Capacity || !entries_[index].used)return;
            entries_[index].pending = false;
            entries_[index].outcome = outcome;
            entries_[index].age = nextAge();
        }

        bool complete(
            const TxRequest& request,
            const TxOutcome& outcome,
            std::uint32_t& replyGeneration)
        {
            const std::size_t index = find(request.requestId);
            if (index == Capacity ||
                !sameFrame(entries_[index].frame,request.frame))
                return false;

            entries_[index].pending = false;
            entries_[index].outcome = outcome;
            entries_[index].age = nextAge();
            replyGeneration = entries_[index].replyGeneration;
            return true;
        }

        std::size_t usedCount() const
        {
            std::size_t result = 0;
            for (const Entry& entry : entries_)
                if (entry.used)++result;
            return result;
        }

        std::size_t pendingCount() const
        {
            std::size_t result = 0;
            for (const Entry& entry : entries_)
                if (entry.used && entry.pending)++result;
            return result;
        }

        static bool sameFrame(const Frame& left,const Frame& right)
        {
            return left.bus == right.bus &&
                left.flags == right.flags &&
                left.dlc == right.dlc &&
                left.id == right.id &&
                left.data == right.data;
        }

    private:
        struct Entry
        {
            bool used = false;
            bool pending = false;
            std::uint32_t requestId = 0;
            Frame frame;
            std::uint32_t replyGeneration = 0;
            std::uint64_t age = 0;
            TxOutcome outcome;
        };

        std::size_t find(std::uint32_t requestId) const
        {
            for (std::size_t index = 0; index < entries_.size(); ++index)
                if (entries_[index].used &&
                    entries_[index].requestId == requestId)
                    return index;
            return Capacity;
        }

        std::size_t allocate() const
        {
            std::size_t oldest = Capacity;
            std::uint64_t oldestAge = UINT64_MAX;
            for (std::size_t index = 0; index < entries_.size(); ++index)
            {
                if (!entries_[index].used)return index;
                if (!entries_[index].pending &&
                    entries_[index].age <= oldestAge)
                {
                    oldestAge = entries_[index].age;
                    oldest = index;
                }
            }
            return oldest;
        }

        std::uint64_t nextAge()
        {
            return ++age_;
        }

        std::array<Entry,Capacity> entries_{};
        std::uint64_t age_ = 0;
    };
}
