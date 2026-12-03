#include "worker_frame.h"

#include <string.h>

enum { frame_prefix_bytes = 4, frame_header_bytes = 24, frame_crc_bytes = 4, frame_minimum_bytes = 32 };

static uint32_t read_u32(const uint8_t *value) {
    return (uint32_t)value[0] | ((uint32_t)value[1] << 8) | ((uint32_t)value[2] << 16) | ((uint32_t)value[3] << 24);
}

static uint16_t read_u16(const uint8_t *value) { return (uint16_t)(value[0] | ((uint16_t)value[1] << 8)); }

static void write_u32(uint8_t *destination, uint32_t value) {
    destination[0] = (uint8_t)value;
    destination[1] = (uint8_t)(value >> 8);
    destination[2] = (uint8_t)(value >> 16);
    destination[3] = (uint8_t)(value >> 24);
}

static void write_u16(uint8_t *destination, uint16_t value) {
    destination[0] = (uint8_t)value;
    destination[1] = (uint8_t)(value >> 8);
}

static uint32_t crc32(const uint8_t *bytes, size_t length) {
    uint32_t crc = 0xffffffffU;
    size_t index;
    for (index = 0; index < length; ++index) {
        unsigned bit;
        crc ^= bytes[index];
        for (bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
    }
    return ~crc;
}

int worker_frame_encode(uint16_t message_type, const uint8_t correlation_id[16], const uint8_t *payload,
                        uint32_t payload_length, uint8_t *destination, size_t destination_capacity, size_t *written) {
    uint32_t envelope_length;
    size_t total_length;
    if (correlation_id == NULL || destination == NULL || written == NULL || (payload == NULL && payload_length != 0U)) return -4;
    if (payload_length > CORSA_WORKER_MAX_PAYLOAD_BYTES) return -2;
    envelope_length = frame_header_bytes + payload_length + frame_crc_bytes;
    total_length = frame_prefix_bytes + (size_t)envelope_length;
    if (destination_capacity < total_length) return -4;
    write_u32(destination, envelope_length);
    write_u16(destination + 4, CORSA_WORKER_PROTOCOL_VERSION);
    write_u16(destination + 6, message_type);
    memcpy(destination + 8, correlation_id, 16);
    write_u32(destination + 24, payload_length);
    if (payload_length != 0U) memcpy(destination + 28, payload, payload_length);
    write_u32(destination + 28 + payload_length, crc32(destination + 4, frame_header_bytes + payload_length));
    *written = total_length;
    return 0;
}

int worker_frame_decode(const uint8_t *source, size_t source_length, worker_frame_view *frame, size_t *consumed) {
    uint32_t envelope_length, payload_length, expected_crc;
    size_t total_length;
    if (source == NULL || frame == NULL || consumed == NULL) return -4;
    *consumed = 0;
    if (source_length < frame_prefix_bytes) return 0;
    envelope_length = read_u32(source);
    if (envelope_length < frame_header_bytes + frame_crc_bytes || envelope_length > frame_header_bytes + frame_crc_bytes + CORSA_WORKER_MAX_PAYLOAD_BYTES) return -2;
    total_length = frame_prefix_bytes + (size_t)envelope_length;
    if (source_length < total_length) return 0;
    expected_crc = read_u32(source + total_length - frame_crc_bytes);
    *consumed = total_length;
    if (crc32(source + frame_prefix_bytes, envelope_length - frame_crc_bytes) != expected_crc) return -1;
    frame->version = read_u16(source + 4);
    frame->message_type = read_u16(source + 6);
    payload_length = read_u32(source + 24);
    if (payload_length != envelope_length - frame_header_bytes - frame_crc_bytes) return -2;
    if (frame->version != CORSA_WORKER_PROTOCOL_VERSION) return -5;
    if (frame->message_type == 0U || frame->message_type > 9U) return -3;
    memcpy(frame->correlation_id, source + 8, 16);
    frame->payload = source + 28;
    frame->payload_length = payload_length;
    return 1;
}

int worker_frame_self_test(void) {
    const uint8_t id[16] = { 1, 2, 3, 4 };
    const uint8_t payload[] = { 9, 8, 7 };
    uint8_t first[64], second[64], damaged[64];
    worker_frame_view frame;
    size_t first_length, second_length, consumed;
    if (worker_frame_encode(1, id, payload, sizeof(payload), first, sizeof(first), &first_length) != 0) return 0;
    if (worker_frame_decode(first, 3, &frame, &consumed) != 0 || consumed != 0) return 0;
    if (worker_frame_decode(first, first_length, &frame, &consumed) != 1 || consumed != first_length || frame.payload_length != sizeof(payload)) return 0;
    if (worker_frame_encode(1, id, payload, sizeof(payload), second, sizeof(second), &second_length) != 0) return 0;
    memcpy(damaged, first, first_length);
    damaged[first_length - 1] ^= 0x80U;
    if (worker_frame_decode(damaged, first_length, &frame, &consumed) != -1 || consumed != first_length) return 0;
    if (worker_frame_decode(second, second_length, &frame, &consumed) != 1) return 0;
    if (worker_frame_encode(65535U, id, payload, sizeof(payload), second, sizeof(second), &second_length) != 0) return 0;
    if (worker_frame_decode(second, second_length, &frame, &consumed) != -3) return 0;
    if (worker_frame_encode(1, id, payload, CORSA_WORKER_MAX_PAYLOAD_BYTES + 1U, second, sizeof(second), &second_length) != -2) return 0;
    return 1;
}
