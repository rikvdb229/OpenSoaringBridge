if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/logic.cpp src/rf_test.cpp
        INCLUDE_DIRS include
        REQUIRES nmea
        PRIV_REQUIRES ble_nmea esp_timer freertos log wifi_ap
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    # Host build (host_tests): pure logic only, no WiFi / BLE / FreeRTOS.
    add_library(rf_test STATIC src/logic.cpp)
    target_include_directories(rf_test PUBLIC include)
    target_link_libraries(rf_test PUBLIC nmea)
    target_compile_features(rf_test PUBLIC cxx_std_20)
endif()
