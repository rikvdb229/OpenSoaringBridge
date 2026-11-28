add_executable(test_nmea
    test_checksum.cpp
    test_line_reader.cpp
    test_pflac_ack.cpp
    test_c_record.cpp
)
target_link_libraries(test_nmea PRIVATE nmea GTest::gtest_main)
gtest_discover_tests(test_nmea)
