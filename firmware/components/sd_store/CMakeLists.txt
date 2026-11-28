idf_component_register(
    SRCS src/sd_store.cpp
    INCLUDE_DIRS include
    REQUIRES
        fatfs
        sdmmc
        esp_driver_gpio
        esp_driver_spi
        esp_driver_sdspi
        esp_timer
        log
        vfs
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
