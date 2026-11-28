idf_component_register(
    SRCS src/config_store.cpp
    INCLUDE_DIRS include
    REQUIRES telemetry port_config nvs_flash log esp_hw_support
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
