add_executable(test_board_ui
    test_board_ui.cpp
)
target_link_libraries(test_board_ui PRIVATE board_ui GTest::gtest_main)
gtest_discover_tests(test_board_ui)
