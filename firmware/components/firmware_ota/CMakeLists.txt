idf_component_register(
    SRCS src/firmware_ota.cpp
    INCLUDE_DIRS include
    REQUIRES
        esp_app_format
        app_update
        esp_partition
        esp_system
        esp_timer
        freertos
        log
        sd_store
        config_store
        board_ui
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
