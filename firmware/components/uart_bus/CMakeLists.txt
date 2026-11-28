idf_component_register(
    SRCS
        src/bus.cpp
        src/esp_transport.cpp
    INCLUDE_DIRS include
    REQUIRES
        esp_driver_uart
        esp_driver_gpio
        flarm_session
        port_config
        esp_timer
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
