if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/port_config.cpp
        INCLUDE_DIRS include
        REQUIRES ddb_scanner
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    add_library(port_config STATIC src/port_config.cpp)
    target_include_directories(port_config PUBLIC include)
    target_link_libraries(port_config PUBLIC ddb_scanner)
    target_compile_features(port_config PUBLIC cxx_std_20)
endif()
