#pragma once

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <vector>

// Ограниченное кольцо с политикой drop-oldest. Производитель никогда не ждёт
// освобождения места и поток не накапливает всё более старые CAN-кадры.
template<typename T>
class BOUNDED_Ring
{
public:
    explicit BOUNDED_Ring(std::size_t capacity):buffer(capacity)
    {
    }

    bool push_drop_oldest(const T& value)
    {
        std::lock_guard<std::mutex> lock(mutex);
        bool dropped = false;

        if (count == buffer.size())
        {
            head = (head + 1) % buffer.size();
            --count;
            dropped = true;
        }

        const std::size_t tail = (head + count) % buffer.size();
        buffer[tail] = value;
        ++count;
        high_watermark_value = std::max(high_watermark_value,count);
        return dropped;
    }

    std::size_t pop_batch(std::size_t maximum,std::vector<T>& output)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const std::size_t amount = std::min(maximum,count);
        output.clear();
        output.reserve(amount);

        for (std::size_t index = 0; index < amount; ++index)
        {
            output.push_back(buffer[head]);
            head = (head + 1) % buffer.size();
        }

        count -= amount;
        return amount;
    }

    std::size_t size() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return count;
    }

    std::size_t high_watermark() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return high_watermark_value;
    }

private:
    mutable std::mutex mutex;
    std::vector<T> buffer;
    std::size_t head = 0;
    std::size_t count = 0;
    std::size_t high_watermark_value = 0;
};
