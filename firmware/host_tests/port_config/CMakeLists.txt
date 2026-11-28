add_executable(test_port_config test_port_config.cpp test_app_link.cpp test_unit_password.cpp)
# unit_password.hpp is header-only; config_store itself is not built for the host.
target_include_directories(test_port_config PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../components/config_store/include)
target_link_libraries(test_port_config PRIVATE port_config GTest::gtest_main)
gtest_discover_tests(test_port_config)
