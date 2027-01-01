add_executable(mtbddtest mtbddtest.cpp)

target_link_libraries(mtbddtest
    PRIVATE
        ${PROJECT_NAME}
)

set_target_properties(mtbddtest PROPERTIES
    FOLDER "Examples"
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

# The out-of-memory checks make single allocations of the library fail.
# --wrap sends the library's calls (it is linked statically) to the wrappers
# in mtbddtest.cpp. Without it the checks are skipped with a note on stderr.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_property(TARGET mtbddtest APPEND_STRING PROPERTY
        LINK_FLAGS " -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc")
    target_compile_definitions(mtbddtest PRIVATE MTBDDTEST_WRAP_ALLOC)
endif()

configure_file(expected expected COPYONLY)
configure_file(runtest runtest COPYONLY)
