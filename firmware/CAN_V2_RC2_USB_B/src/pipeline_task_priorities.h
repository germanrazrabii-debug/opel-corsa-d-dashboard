#pragma once

#include <cstdint>

#ifndef CAN_RELEASE_READER_TASK_PRIORITY
#define CAN_RELEASE_READER_TASK_PRIORITY 22
#endif
#ifndef CAN_RELEASE_TCP_TASK_PRIORITY
#define CAN_RELEASE_TCP_TASK_PRIORITY 7
#endif
#ifndef CAN_RELEASE_RAW_TASK_PRIORITY
#define CAN_RELEASE_RAW_TASK_PRIORITY 6
#endif

namespace PipelineTaskPriorities
{
    inline constexpr std::uint32_t CAN_READER =
        CAN_RELEASE_READER_TASK_PRIORITY;
    inline constexpr std::uint32_t TCP_WRITER =
        CAN_RELEASE_TCP_TASK_PRIORITY;
    inline constexpr std::uint32_t RAW_PRODUCER =
        CAN_RELEASE_RAW_TASK_PRIORITY;

    static_assert(
        CAN_READER > TCP_WRITER && TCP_WRITER > RAW_PRODUCER &&
        RAW_PRODUCER > 0U,
        "Pipeline priorities must protect MCP2515 RX before draining TCP");
}
