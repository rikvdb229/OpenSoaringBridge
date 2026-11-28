if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/parsers.cpp src/live_state.cpp src/nav.cpp src/waypoint.cpp src/pilot.cpp src/task.cpp src/flight_phase.cpp
        INCLUDE_DIRS include
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    add_library(telemetry STATIC src/parsers.cpp src/live_state.cpp src/nav.cpp src/waypoint.cpp src/pilot.cpp src/task.cpp src/flight_phase.cpp)
    target_include_directories(telemetry PUBLIC include)
    target_compile_features(telemetry PUBLIC cxx_std_20)
endif()
