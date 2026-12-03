#pragma once

#include <stdint.h>

/* Windows named-pipe bridge for the Corsa versioned worker frame protocol. */
typedef void (*corsa_worker_command_handler_t)(uint16_t type, const uint8_t * payload, uint32_t payload_length, const uint8_t correlation_id[16]);
int corsa_worker_bridge_init(int argc, const char * argv[]);
void corsa_worker_bridge_set_command_handler(corsa_worker_command_handler_t handler);
void corsa_worker_bridge_emit_ready(void);
void corsa_worker_bridge_emit_state(const char * json);
void corsa_worker_bridge_emit_media(const char * json);
void corsa_worker_bridge_emit_error(const char * detail);
void corsa_worker_bridge_complete_command(const uint8_t correlation_id[16], const char * json);
