if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/arbiter.cpp
        INCLUDE_DIRS include
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    # Host build (host_tests) — plain static library.
    add_library(rmb_arbiter STATIC src/arbiter.cpp)
    target_include_directories(rmb_arbiter PUBLIC include)
    target_compile_features(rmb_arbiter PUBLIC cxx_std_20)
endif()
