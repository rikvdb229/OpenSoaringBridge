if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/logic.cpp src/charge_port.cpp
        INCLUDE_DIRS include
        REQUIRES esp_driver_gpio
        PRIV_REQUIRES esp_adc esp_driver_tsens esp_driver_usb_serial_jtag esp_timer freertos log
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    # Host build (host_tests) — pure logic only, no GPIO / sensor drivers.
    add_library(charge_port STATIC src/logic.cpp)
    target_include_directories(charge_port PUBLIC include)
    target_compile_features(charge_port PUBLIC cxx_std_20)
endif()
