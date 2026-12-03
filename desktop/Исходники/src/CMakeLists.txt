qt_add_library(CorsaFinalCore STATIC
    GLOBAL.h
    protocol/T_ID.h
    protocol/T_ID.cpp
    protocol/packet.h
    protocol/packet_log.h
    protocol/packet_log.cpp
    protocol/coder.h
    protocol/coder.cpp
    protocol/stream_parser.h
    protocol/stream_parser.cpp
    protocol/can_wire_codec.h
    protocol/can_wire_codec.cpp
    usb_v2/usb_v2_protocol.h
    usb_v2/usb_v2_protocol.cpp
    usb/usb_serial_worker.h
    usb/usb_serial_worker.cpp
    usb/usb_device_manager.h
    usb/usb_rx_mailbox.h
    usb/usb_device_manager.cpp
    can/can_types.h
    can/can_stream_service.h
    can/can_stream_service.cpp
    can/can_command_service.h
    can/can_command_service.cpp
    diagnostics/can_tx_broker.h
    diagnostics/ipc_status_reader.h
    diagnostics/ipc_status_reader.cpp
    diagnostics/can_tx_broker.cpp
    diagnostics/gvret_server.h
    diagnostics/gvret_server.cpp
    diagnostics/elm327_server.h
    diagnostics/elm327_server.cpp
    util/bounded_ring.h
    util/startup_log.h
    util/startup_log.cpp
    state/device_registry.h
    state/device_registry.cpp
    state/current_state.h
    state/state_store.h
    state/state_store.cpp
    storage/disk_logger.h
    storage/disk_logger.cpp
    storage/can_frame_logger.h
    storage/can_frame_logger.cpp
    storage/tx_audit.cpp
    can/tx_policy.h
    final/corsa_v28_decoder.h
    final/corsa_v28_decoder.cpp
    final/log_service.h
    final/log_service.cpp
    final/vehicle_state.h
    final/fuel_sample.h
    final/vehicle_state.cpp
    final/vehicle_state_bridge.h
    final/vehicle_state_bridge.cpp
    final/frontend_ipc.h
    final/frontend_ipc.cpp
    audio/audio_service_client.h
    audio/audio_service_client.cpp
)

target_include_directories(CorsaFinalCore
    PUBLIC
        ${CMAKE_BINARY_DIR}/generated
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CORSA_PROTOCOL_INCLUDE_DIR}
)

target_link_libraries(CorsaFinalCore
    PUBLIC
        Qt::Core
        Qt::Network
        Qt::Sql
        Qt::SerialPort
        Qt::WebSockets
)

if(MINGW OR CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(CorsaFinalCore PRIVATE -Wall -Wextra -Wpedantic)
endif()

qt_add_executable(Corsa_FINAL_V1
    main.cpp
)

target_link_libraries(Corsa_FINAL_V1 PRIVATE CorsaFinalCore)
set_target_properties(Corsa_FINAL_V1 PROPERTIES WIN32_EXECUTABLE TRUE OUTPUT_NAME "Corsa_Backend")
install(TARGETS Corsa_FINAL_V1 RUNTIME DESTINATION backend)

