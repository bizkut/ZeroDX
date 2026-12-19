add_library(zdx-scope STATIC scope.cpp)
target_include_directories(zdx-scope PUBLIC ${PROJECT_SOURCE_DIR})
target_compile_features(zdx-scope PUBLIC cxx_std_20)

if(BUILD_TESTING)
    add_executable(zdx-scope-test scope_test.cpp)
    target_link_libraries(zdx-scope-test PRIVATE zdx-scope)
    add_test(NAME zdx-scope COMMAND zdx-scope-test)
endif()
