cmake_minimum_required(VERSION 3.25)

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION.txt"
    CORSA_FINAL_VERSION LIMIT_COUNT 1)
string(STRIP "${CORSA_FINAL_VERSION}" CORSA_FINAL_VERSION)
if(NOT CORSA_FINAL_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR
        "VERSION.txt must use MAJOR.MINOR.PATCH.BUILD; got: ${CORSA_FINAL_VERSION}")
endif()

project(Corsa_FINAL_V1 VERSION ${CORSA_FINAL_VERSION} LANGUAGES CXX)

include(GNUInstallDirs)

find_package(Qt6 6.5 REQUIRED COMPONENTS
    Core
    Network
    Sql
    SerialPort
    WebSockets
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

qt_standard_project_setup()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/release_version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/release_version.h"
    @ONLY)

set(CORSA_PROTOCOL_INCLUDE_DIR
    ""
    CACHE PATH
    "Directory containing the shared telemetry_ids.h and can_protocol.h")

if(CORSA_PROTOCOL_INCLUDE_DIR STREQUAL "")
    if(NOT "$ENV{CORSA_PROTOCOL_DIR}" STREQUAL "")
        file(TO_CMAKE_PATH
            "$ENV{CORSA_PROTOCOL_DIR}"
            CORSA_PROTOCOL_DEFAULT_DIR)
    elseif(NOT "$ENV{CORSA_DEPENDENCIES_DIR}" STREQUAL "")
        set(CORSA_PROTOCOL_DEFAULT_DIR "$ENV{CORSA_DEPENDENCIES_DIR}/CorsaProtocol_RC2")
    else()
        set(CORSA_PROTOCOL_DEFAULT_DIR
            "${CMAKE_CURRENT_SOURCE_DIR}/../Зависимости/CorsaProtocol_RC2")
    endif()

    set(CORSA_PROTOCOL_INCLUDE_DIR
        "${CORSA_PROTOCOL_DEFAULT_DIR}"
        CACHE PATH
        "Directory containing the shared telemetry_ids.h and can_protocol.h"
        FORCE)
endif()

if(NOT EXISTS "${CORSA_PROTOCOL_INCLUDE_DIR}/telemetry_ids.h" OR
   NOT EXISTS "${CORSA_PROTOCOL_INCLUDE_DIR}/can_protocol.h")
    message(FATAL_ERROR
        "Shared protocol headers were not found. Set CORSA_PROTOCOL_DIR "
        "or -DCORSA_PROTOCOL_INCLUDE_DIR=<path>; current value: "
        "${CORSA_PROTOCOL_INCLUDE_DIR}")
endif()

message(STATUS "FINAL product source: ${CMAKE_CURRENT_SOURCE_DIR}")
message(STATUS "Shared protocol headers (read-only): ${CORSA_PROTOCOL_INCLUDE_DIR}")

option(BUILD_TESTING "Build the external regression suite" OFF)
include(CTest)
add_subdirectory(src)
if(BUILD_TESTING)
    if(NOT "$ENV{CORSA_TEST_DIR}" STREQUAL "")
        set(CORSA_TEST_SOURCE_DIR "$ENV{CORSA_TEST_DIR}")
    else()
        set(CORSA_TEST_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Тесты")
    endif()
    add_subdirectory("${CORSA_TEST_SOURCE_DIR}/native"
        "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()
