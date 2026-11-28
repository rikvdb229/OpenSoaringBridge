if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/ddb_scanner.cpp
        INCLUDE_DIRS include
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    add_library(ddb_scanner STATIC src/ddb_scanner.cpp)
    target_include_directories(ddb_scanner PUBLIC include)
    target_compile_features(ddb_scanner PUBLIC cxx_std_20)
endif()
