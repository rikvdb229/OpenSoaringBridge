idf_component_register(
    SRCS src/manager.cpp
    INCLUDE_DIRS include
    REQUIRES uart_bus flarm_session bincom freertos log esp_timer
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
