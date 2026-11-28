add_executable(test_ddb_scanner
    test_ddb_scanner.cpp
)
target_link_libraries(test_ddb_scanner PRIVATE ddb_scanner GTest::gtest_main)
gtest_discover_tests(test_ddb_scanner)
