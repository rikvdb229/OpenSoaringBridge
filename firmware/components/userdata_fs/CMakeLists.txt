idf_component_register(
    SRCS src/userdata_fs.cpp
    INCLUDE_DIRS include
    REQUIRES
        log
        vfs
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
