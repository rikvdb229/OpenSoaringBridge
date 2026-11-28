idf_component_register(
    SRCS src/captive_portal.cpp
    INCLUDE_DIRS include
    REQUIRES lwip log freertos
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
