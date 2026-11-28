add_executable(test_flarm_session
    fake_transport.hpp
    test_session.cpp
    test_coord.cpp
    test_pflac.cpp
)
target_link_libraries(test_flarm_session PRIVATE flarm_session GTest::gtest_main)
gtest_discover_tests(test_flarm_session)
