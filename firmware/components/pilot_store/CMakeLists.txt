idf_component_register(
    SRCS src/pilot_store.cpp
    INCLUDE_DIRS include
    REQUIRES
        telemetry
        sd_store
        userdata_fs
        log
        vfs
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
