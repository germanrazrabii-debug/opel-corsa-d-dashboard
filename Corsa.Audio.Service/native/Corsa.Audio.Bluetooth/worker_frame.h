#pragma once

#include <stddef.h>
#include <stdint.h>

#define CORSA_WORKER_PROTOCOL_VERSION 1U
#define CORSA_WORKER_MAX_PAYLOAD_BYTES 1048576U

typedef struct worker_frame_view {
    uint16_t version;
    uint16_t message_type;
    uint8_t correlation_id[16];
    const uint8_t *payload;
    uint32_t payload_length;
} worker_frame_view;

int worker_frame_encode(uint16_t message_type, const uint8_t correlation_id[16], const uint8_t *payload,
                        uint32_t payload_length, uint8_t *destination, size_t destination_capacity, size_t *written);
int worker_frame_decode(const uint8_t *source, size_t source_length, worker_frame_view *frame, size_t *consumed);
int worker_frame_self_test(void);
