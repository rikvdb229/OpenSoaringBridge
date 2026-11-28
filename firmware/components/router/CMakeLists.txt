idf_component_register(
    SRCS
        src/router.cpp
        src/boot_recovery.cpp
        src/autobaud.cpp
    INCLUDE_DIRS include
    REQUIRES
        uart_bus
        nmea
        flarm_session
        bincom
        tcp_nmea
        session_manager
        port_config
        freertos
        log
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
