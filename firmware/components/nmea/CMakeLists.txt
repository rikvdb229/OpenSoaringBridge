if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/checksum.cpp src/line_reader.cpp src/pflac_ack.cpp src/c_record.cpp
        INCLUDE_DIRS include
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    add_library(nmea STATIC src/checksum.cpp src/line_reader.cpp src/pflac_ack.cpp src/c_record.cpp)
    target_include_directories(nmea PUBLIC include)
    target_compile_features(nmea PUBLIC cxx_std_20)
endif()
