add_executable(test_bincom
    test_crc16.cpp
    test_escape.cpp
    test_build_frame.cpp
    test_parse_frame.cpp
    test_roundtrip.cpp
    test_frame_watch.cpp
)
target_link_libraries(test_bincom PRIVATE bincom GTest::gtest_main)
gtest_discover_tests(test_bincom)
