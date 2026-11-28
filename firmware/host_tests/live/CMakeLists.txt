if(NOT WIN32)
    message(STATUS "flarm_live host binary: skipped on non-Windows (Win32 serial impl only for now)")
    return()
endif()

add_executable(flarm_live
    host_serial_transport.cpp
    flarm_live.cpp
)
target_link_libraries(flarm_live PRIVATE flarm_session)
