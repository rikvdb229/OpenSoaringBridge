add_executable(test_charge_port
    test_charge_port.cpp
)
target_link_libraries(test_charge_port PRIVATE charge_port GTest::gtest_main)
gtest_discover_tests(test_charge_port)
