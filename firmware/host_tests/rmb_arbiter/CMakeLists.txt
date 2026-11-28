add_executable(test_rmb_arbiter
    test_arbiter.cpp
)
target_link_libraries(test_rmb_arbiter PRIVATE rmb_arbiter GTest::gtest_main)
gtest_discover_tests(test_rmb_arbiter)
