if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/session.cpp src/pflac.cpp src/coord.cpp src/declaration.cpp
        INCLUDE_DIRS include
        REQUIRES bincom nmea
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    add_library(flarm_session STATIC
        src/session.cpp src/pflac.cpp src/coord.cpp src/declaration.cpp)
    target_include_directories(flarm_session PUBLIC include)
    target_link_libraries(flarm_session PUBLIC bincom nmea)
    target_compile_features(flarm_session PUBLIC cxx_std_20)
endif()
