add_executable(test_rf_test
    test_rf_test.cpp
)
target_link_libraries(test_rf_test PRIVATE rf_test nmea GTest::gtest_main)
gtest_discover_tests(test_rf_test)
