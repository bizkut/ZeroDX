add_library(zdx-cw STATIC cw.cpp)

if(BUILD_TESTING)
    add_executable(zdx-cw-test test.cpp)
    target_link_libraries(zdx-cw-test PRIVATE zdx-cw)
    add_test(NAME zdx-cw COMMAND zdx-cw-test)
endif()
