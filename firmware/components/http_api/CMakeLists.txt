idf_component_register(
    SRCS
        src/server.cpp
        src/internal.cpp
        src/routes_status.cpp
        src/routes_session.cpp
        src/routes_flights.cpp
        src/routes_flarm.cpp
        src/routes_pilots.cpp
        src/routes_tasks.cpp
        src/routes_aircraft.cpp
        src/routes_waypoints.cpp
        src/routes_nav.cpp
        src/routes_config.cpp
        src/routes_storage.cpp
        src/routes_firmware.cpp
        src/routes_captive.cpp
        src/routes_rf.cpp
    INCLUDE_DIRS include
    REQUIRES
        esp_http_server
        espcoredump
        session_manager
        tcp_nmea
        flarm_session
        bincom
        router
        telemetry
        charge_port
        board_ui
        config_store
        port_config
        nvs_flash
        ws_server
        nmea
        log
        esp_timer
        esp_app_format
        app_update
        firmware_ota
        wifi_ap
        ble_nmea
        rf_test
        rmb_arbiter
        sd_store
        wp_store
        pilot_store
        task_store
    EMBED_FILES
        ${CMAKE_CURRENT_BINARY_DIR}/index.html.gz
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)

# ---- Portal bundle pipeline -------------------------------------------------
# Source split: assets/portal.html + portal.css + portal.js are bundled and
# gzipped at build time into a single index.html.gz, which is then
# EMBED_FILES'd above and served with Content-Encoding: gzip from
# src/routes_status.cpp::root_handler. Best-practice ESP32 portal pattern
# (WLED, Tasmota, ESPHome): one HTTP request, ~28% of raw size over the air,
# editable sources.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(_portal_assets
    ${CMAKE_CURRENT_SOURCE_DIR}/assets/portal.html
    ${CMAKE_CURRENT_SOURCE_DIR}/assets/portal.css
    ${CMAKE_CURRENT_SOURCE_DIR}/assets/portal.js
)
add_custom_command(
    OUTPUT  ${CMAKE_CURRENT_BINARY_DIR}/index.html.gz
    COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/bundle_portal.py
            --src ${CMAKE_CURRENT_SOURCE_DIR}/assets
            --out ${CMAKE_CURRENT_BINARY_DIR}/index.html.gz
    DEPENDS ${_portal_assets}
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/bundle_portal.py
    COMMENT "Bundling + gzipping portal (portal.html + portal.css + portal.js)"
    VERBATIM
)
add_custom_target(http_api_portal_bundle
    DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/index.html.gz
)
add_dependencies(${COMPONENT_LIB} http_api_portal_bundle)
