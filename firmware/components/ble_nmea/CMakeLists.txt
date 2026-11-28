idf_component_register(
    SRCS src/server.cpp
    INCLUDE_DIRS include
    REQUIRES
        bt
        log
        nvs_flash
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
