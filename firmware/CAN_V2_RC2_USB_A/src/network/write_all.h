#pragma once

#include <cstddef>
#include <cstdint>

namespace Network
{
namespace Detail
{
    struct WriteAllResult
    {
        bool success = false;
        std::size_t bytesWritten = 0;
        std::uint32_t retries = 0;
    };

    // Чистый алгоритм полной записи. Callback-форма позволяет проверить
    // partial write, timeout и disconnect без Wi-Fi и ESP32.
    template<
        typename Connected,
        typename Write,
        typename Now,
        typename Pause>
    WriteAllResult writeAll(
        const std::uint8_t* data,
        std::size_t length,
        std::uint32_t idleTimeoutMs,
        std::uint32_t absoluteTimeoutMs,
        Connected connected,
        Write write,
        Now now,
        Pause pause)
    {
        WriteAllResult result;
        if (data == nullptr && length != 0)return result;
        if (length == 0)
        {
            result.success = true;
            return result;
        }

        const std::uint32_t startedAt = now();
        std::uint32_t lastProgressAt = startedAt;
        while (result.bytesWritten < length)
        {
            if (!connected())return result;
            if (static_cast<std::uint32_t>(
                    now() - startedAt) >= absoluteTimeoutMs)
                return result;
            if (static_cast<std::uint32_t>(
                    now() - lastProgressAt) >= idleTimeoutMs)
                return result;

            const std::size_t remaining = length - result.bytesWritten;
            std::size_t written = write(
                data + result.bytesWritten,remaining);
            if (written > remaining)written = remaining;

            if (written != 0)
            {
                result.bytesWritten += written;
                lastProgressAt = now();
                if (written < remaining)++result.retries;
                continue;
            }

            ++result.retries;
            if (static_cast<std::uint32_t>(
                    now() - startedAt) >= absoluteTimeoutMs)
                return result;
            if (static_cast<std::uint32_t>(
                    now() - lastProgressAt) >= idleTimeoutMs)
                return result;
            pause();
        }

        result.success = true;
        return result;
    }
}
}
