add_executable(test_telemetry
    test_parsers.cpp
    test_live_state.cpp
    test_nav.cpp
    test_waypoint.cpp
    test_pilot.cpp
    test_task.cpp
    test_flight_phase.cpp
)
target_link_libraries(test_telemetry PRIVATE telemetry GTest::gtest_main)
gtest_discover_tests(test_telemetry)
