#include "corsa_worker_bridge.h"
#include "worker_frame.h"
#include "btstack_run_loop.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

enum { CORSA_WORKER_READY = 1, CORSA_WORKER_STATE = 2, CORSA_WORKER_MEDIA = 3, CORSA_WORKER_COMMAND = 4, CORSA_WORKER_COMMAND_RESULT = 5, CORSA_WORKER_ERROR = 6, CORSA_WORKER_SHUTDOWN = 7, CORSA_WORKER_HEARTBEAT = 8 };
enum { CORSA_QUEUE_CAPACITY = 32, CORSA_COMMAND_MAX_BYTES = 2048, CORSA_READ_BUFFER_BYTES = 8192 };

typedef struct corsa_command {
    uint16_t type;
    uint8_t correlation_id[16];
    uint32_t length;
    uint8_t payload[CORSA_COMMAND_MAX_BYTES];
} corsa_command_t;

static HANDLE corsa_pipe = INVALID_HANDLE_VALUE;
static HANDLE corsa_reader_thread;
static CRITICAL_SECTION corsa_write_lock;
static CRITICAL_SECTION corsa_queue_lock;
static corsa_command_t corsa_queue[CORSA_QUEUE_CAPACITY];
static uint8_t corsa_queue_read;
static uint8_t corsa_queue_write;
static uint8_t corsa_queue_count;
static corsa_worker_command_handler_t corsa_command_handler;
static btstack_context_callback_registration_t corsa_dispatch_registration;
static btstack_timer_source_t corsa_heartbeat_timer;

static void corsa_worker_bridge_emit(uint16_t type, const uint8_t correlation_id[16], const char * json){
    uint8_t frame[4096];
    uint8_t correlation[16] = { 0 };
    size_t written = 0;
    DWORD transferred = 0;
    uint32_t length = json == NULL ? 0U : (uint32_t) strlen(json);
    if (correlation_id != NULL) memcpy(correlation, correlation_id, sizeof(correlation));
    if (corsa_pipe == INVALID_HANDLE_VALUE) return;
    if (worker_frame_encode(type, correlation, (const uint8_t *) json, length, frame, sizeof(frame), &written) != 0) return;
    EnterCriticalSection(&corsa_write_lock);
    if (!WriteFile(corsa_pipe, frame, (DWORD) written, &transferred, NULL) || transferred != written){
        CloseHandle(corsa_pipe);
        corsa_pipe = INVALID_HANDLE_VALUE;
    }
    LeaveCriticalSection(&corsa_write_lock);
}

static int corsa_worker_bridge_enqueue(const worker_frame_view * frame){
    corsa_command_t * command;
    if (frame->payload_length > CORSA_COMMAND_MAX_BYTES) return -1;
    EnterCriticalSection(&corsa_queue_lock);
    if (corsa_queue_count == CORSA_QUEUE_CAPACITY){ LeaveCriticalSection(&corsa_queue_lock); return -2; }
    command = &corsa_queue[corsa_queue_write];
    command->type = frame->message_type;
    memcpy(command->correlation_id, frame->correlation_id, sizeof(command->correlation_id));
    command->length = frame->payload_length;
    if (command->length != 0U) memcpy(command->payload, frame->payload, command->length);
    corsa_queue_write = (uint8_t)((corsa_queue_write + 1U) % CORSA_QUEUE_CAPACITY);
    corsa_queue_count++;
    LeaveCriticalSection(&corsa_queue_lock);
    return 0;
}

static void corsa_worker_bridge_dispatch(void * context){
    corsa_command_t command;
    UNUSED(context);
    while (1){
        EnterCriticalSection(&corsa_queue_lock);
        if (corsa_queue_count == 0U){ LeaveCriticalSection(&corsa_queue_lock); return; }
        command = corsa_queue[corsa_queue_read];
        corsa_queue_read = (uint8_t)((corsa_queue_read + 1U) % CORSA_QUEUE_CAPACITY);
        corsa_queue_count--;
        LeaveCriticalSection(&corsa_queue_lock);
        if (corsa_command_handler != NULL){
            corsa_command_handler(command.type, command.payload, command.length, command.correlation_id);
        } else {
            corsa_worker_bridge_emit(CORSA_WORKER_COMMAND_RESULT, command.correlation_id, "{\"state\":\"unsupported\",\"error\":\"command_handler_unavailable\"}");
        }
    }
}

static void corsa_worker_bridge_heartbeat(btstack_timer_source_t * timer){
    corsa_worker_bridge_emit(CORSA_WORKER_HEARTBEAT, NULL, "{\"state\":\"alive\"}");
    btstack_run_loop_set_timer(timer, 5000);
    btstack_run_loop_add_timer(timer);
}

static DWORD WINAPI corsa_worker_bridge_reader(void * ignored){
    uint8_t buffer[CORSA_READ_BUFFER_BYTES];
    size_t used = 0U;
    UNUSED(ignored);
    while (corsa_pipe != INVALID_HANDLE_VALUE){
        DWORD received = 0;
        worker_frame_view frame;
        size_t consumed = 0U;
        int decoded;
        if (!ReadFile(corsa_pipe, buffer + used, (DWORD)(sizeof(buffer) - used), &received, NULL) || received == 0U) break;
        used += received;
        while (used != 0U){
            decoded = worker_frame_decode(buffer, used, &frame, &consumed);
            if (decoded == 0) break;
            if (consumed == 0U){ used = 0U; break; }
            if (decoded == 1 && (frame.message_type == CORSA_WORKER_COMMAND || frame.message_type == CORSA_WORKER_SHUTDOWN)){
                if (corsa_worker_bridge_enqueue(&frame) != 0){
                    corsa_worker_bridge_emit(CORSA_WORKER_COMMAND_RESULT, frame.correlation_id, "{\"state\":\"failed\",\"error\":\"command_queue_full\"}");
                } else {
                    btstack_run_loop_execute_on_main_thread(&corsa_dispatch_registration);
                }
            }
            memmove(buffer, buffer + consumed, used - consumed);
            used -= consumed;
        }
        if (used == sizeof(buffer)) used = 0U;
    }
    return 0;
}

int corsa_worker_bridge_init(int argc, const char * argv[]){
    const char * pipe_name = NULL;
    char path[512];
    int index;
    for (index = 1; index + 1 < argc; ++index){
        if (strcmp(argv[index], "--pipe") == 0){ pipe_name = argv[index + 1]; break; }
    }
    if (pipe_name == NULL) return 0;
    if (snprintf(path, sizeof(path), "\\\\.\\pipe\\%s", pipe_name) < 0) return -1;
    if (!WaitNamedPipeA(path, 10000)){
        printf("Corsa worker pipe unavailable: %lu\n", GetLastError());
        return -1;
    }
    corsa_pipe = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (corsa_pipe == INVALID_HANDLE_VALUE){
        printf("Corsa worker pipe open failed: %lu\n", GetLastError());
        return -1;
    }
    InitializeCriticalSection(&corsa_write_lock);
    InitializeCriticalSection(&corsa_queue_lock);
    corsa_dispatch_registration.callback = corsa_worker_bridge_dispatch;
    corsa_dispatch_registration.context = NULL;
    btstack_run_loop_set_timer_handler(&corsa_heartbeat_timer, corsa_worker_bridge_heartbeat);
    btstack_run_loop_set_timer(&corsa_heartbeat_timer, 5000);
    btstack_run_loop_add_timer(&corsa_heartbeat_timer);
    corsa_worker_bridge_emit(CORSA_WORKER_READY, NULL, "{\"state\":\"booting\"}");
    corsa_reader_thread = CreateThread(NULL, 0, corsa_worker_bridge_reader, NULL, 0, NULL);
    if (corsa_reader_thread == NULL){ corsa_worker_bridge_emit_error("{\"error\":\"reader_thread_failed\"}"); return -1; }
    return 0;
}

void corsa_worker_bridge_set_command_handler(corsa_worker_command_handler_t handler){ corsa_command_handler = handler; }
void corsa_worker_bridge_emit_ready(void){ corsa_worker_bridge_emit(CORSA_WORKER_READY, NULL, "{\"state\":\"ready\"}"); }
void corsa_worker_bridge_emit_state(const char * json){ corsa_worker_bridge_emit(CORSA_WORKER_STATE, NULL, json); }
void corsa_worker_bridge_emit_media(const char * json){ corsa_worker_bridge_emit(CORSA_WORKER_MEDIA, NULL, json); }
void corsa_worker_bridge_emit_error(const char * detail){ corsa_worker_bridge_emit(CORSA_WORKER_ERROR, NULL, detail == NULL ? "{\"error\":\"unknown\"}" : detail); }
void corsa_worker_bridge_complete_command(const uint8_t correlation_id[16], const char * json){ corsa_worker_bridge_emit(CORSA_WORKER_COMMAND_RESULT, correlation_id, json); }
