idf_component_register(
    SRCS
        src/server.cpp
        src/ddb_lookup.cpp
    INCLUDE_DIRS include
    REQUIRES
        esp_http_server
        telemetry
        charge_port
        rmb_arbiter
        esp_timer
        log
        lwip
        ddb_scanner
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
