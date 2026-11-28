idf_component_register(
    SRCS app_main.cpp
    INCLUDE_DIRS "."
    REQUIRES
        bincom
        nmea
        flarm_session
        uart_bus
        router
        tcp_nmea
        wifi_ap
        session_manager
        telemetry
        ble_nmea
        rf_test
        board_ui
        charge_port
        ws_server
        http_api
        config_store
        port_config
        rmb_arbiter
        sd_store
        wp_store
        pilot_store
        task_store
        firmware_ota
        captive_portal
    PRIV_REQUIRES
        app_update
        esp_coex
        esp_driver_gpio
        esp_partition
        esp_timer
        freertos
        log
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
