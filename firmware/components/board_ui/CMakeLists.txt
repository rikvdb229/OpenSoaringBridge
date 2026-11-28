if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/logic.cpp src/board_ui.cpp
        INCLUDE_DIRS include
        REQUIRES esp_driver_gpio esp_driver_ledc
        PRIV_REQUIRES esp_timer freertos log
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    # Host build (host_tests) — pure logic only, no GPIO driver.
    add_library(board_ui STATIC src/logic.cpp)
    target_include_directories(board_ui PUBLIC include)
    target_compile_features(board_ui PUBLIC cxx_std_20)
endif()
