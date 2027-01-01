add_executable(apitest apitest.cxx)

target_link_libraries(apitest
    PRIVATE
        ${PROJECT_NAME}
)

set_target_properties(apitest PROPERTIES
    FOLDER "Examples"
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

# Lets the out-of-memory tests fail a chosen allocation of the library. Needs a
# GNU-style linker and a static library.
get_target_property(_buddy_type ${PROJECT_NAME} TYPE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND _buddy_type STREQUAL "STATIC_LIBRARY")
    target_compile_definitions(apitest PRIVATE APITEST_WRAP_ALLOC)
    # LINK_FLAGS, not target_link_options: that needs CMake 3.13.
    set_property(TARGET apitest APPEND_STRING PROPERTY
        LINK_FLAGS " -Wl,--wrap=malloc,--wrap=calloc")
endif()

configure_file(expected expected COPYONLY)
configure_file(runtest runtest COPYONLY)
