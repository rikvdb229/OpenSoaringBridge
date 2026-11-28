idf_component_register(
    SRCS
        src/server.cpp
        src/client.cpp
    INCLUDE_DIRS include
    REQUIRES lwip log nmea freertos session_manager flarm_session esp_timer bincom port_config
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
