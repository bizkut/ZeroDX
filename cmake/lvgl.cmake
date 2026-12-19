include(FetchContent)

function(zdx_add_lvgl)
    # Honor the scoped options even under LVGL's older CMake policy version.
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(CONFIG_LV_BUILD_DEMOS OFF)
    set(CONFIG_LV_BUILD_EXAMPLES OFF)
    set(CONFIG_LV_USE_THORVG_INTERNAL OFF)
    set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/config/lv_conf.h")
    FetchContent_Declare(lvgl
        # LVGL v9.5.0
        URL https://codeload.github.com/lvgl/lvgl/tar.gz/85aa60d18b3d5e5588d7b247abf90198f07c8a63
        URL_HASH SHA256=b32747cf6568d86a5cb9d30f53970bec1c7a322cb624c4158d4b0e348324146b
        SOURCE_SUBDIR _source_only)
    FetchContent_MakeAvailable(lvgl)
    add_subdirectory("${lvgl_SOURCE_DIR}" "${lvgl_BINARY_DIR}" EXCLUDE_FROM_ALL)
endfunction()
zdx_add_lvgl()

add_library(zdx-display STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/platform/display.cpp")
target_link_libraries(zdx-display PUBLIC lvgl PRIVATE PNG::PNG)
target_compile_definitions(zdx-display PRIVATE USE_DESKTOP=$<BOOL:${USE_DESKTOP}>)
if(USE_DESKTOP)
    target_link_libraries(zdx-display PRIVATE PkgConfig::SDL2)
endif()
