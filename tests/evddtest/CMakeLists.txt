add_executable(evddtest evddtest.cpp)

target_link_libraries(evddtest
    PRIVATE
        ${PROJECT_NAME}
)

set_target_properties(evddtest PROPERTIES
    FOLDER "Tests"
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

# Lets the out-of-memory tests fail a chosen allocation of the library. Needs a
# GNU-style linker and a static library.
get_target_property(_buddy_type ${PROJECT_NAME} TYPE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND _buddy_type STREQUAL "STATIC_LIBRARY")
    target_compile_definitions(evddtest PRIVATE EVDD_TEST_WRAP_ALLOC)
    target_link_options(evddtest PRIVATE
        -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc)
endif()

configure_file(expected expected COPYONLY)
configure_file(runtest runtest COPYONLY)
