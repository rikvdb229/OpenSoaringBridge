cmake_minimum_required(VERSION 3.20)
project(classic_flarm_bridge_host_tests CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/W4 /permissive-)
else()
  add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()

# Bring in the dual-build components (they compile as static libs on the host).
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/bincom
                 ${CMAKE_BINARY_DIR}/components/bincom)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/nmea
                 ${CMAKE_BINARY_DIR}/components/nmea)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/flarm_session
                 ${CMAKE_BINARY_DIR}/components/flarm_session)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/telemetry
                 ${CMAKE_BINARY_DIR}/components/telemetry)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/rmb_arbiter
                 ${CMAKE_BINARY_DIR}/components/rmb_arbiter)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/ddb_scanner
                 ${CMAKE_BINARY_DIR}/components/ddb_scanner)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/port_config
                 ${CMAKE_BINARY_DIR}/components/port_config)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/board_ui
                 ${CMAKE_BINARY_DIR}/components/board_ui)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/charge_port
                 ${CMAKE_BINARY_DIR}/components/charge_port)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/rf_test
                 ${CMAKE_BINARY_DIR}/components/rf_test)

include(FetchContent)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.15.2
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

enable_testing()
include(GoogleTest)

add_subdirectory(smoke)
add_subdirectory(bincom)
add_subdirectory(nmea)
add_subdirectory(flarm_session)
add_subdirectory(telemetry)
add_subdirectory(rmb_arbiter)
add_subdirectory(ddb_scanner)
add_subdirectory(port_config)
add_subdirectory(board_ui)
add_subdirectory(charge_port)
add_subdirectory(rf_test)
add_subdirectory(live)
