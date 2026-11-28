if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/crc16.cpp src/frame.cpp
        INCLUDE_DIRS include
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    add_library(bincom STATIC src/crc16.cpp src/frame.cpp)
    target_include_directories(bincom PUBLIC include)
    target_compile_features(bincom PUBLIC cxx_std_20)
endif()
