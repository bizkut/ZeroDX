cmake_minimum_required(VERSION 3.22)
project(zerodx VERSION 0.20.24 LANGUAGES C CXX)
option(USE_DESKTOP "SDL simulator instead of Linux framebuffer" ON)
option(ZDX_BUILD_CLI "Build the headless CLI and desktop media preview" ${USE_DESKTOP})
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
include(CTest)
include(FetchContent)
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SNDFILE REQUIRED IMPORTED_TARGET sndfile)
if(USE_DESKTOP OR ZDX_BUILD_CLI)
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
endif()
find_package(SQLite3 REQUIRED)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)
find_package(PNG REQUIRED)

function(add_resampler)
    # libsamplerate 0.2.2 spells its policy range with two dots instead of three.
    set(CMAKE_POLICY_VERSION_MINIMUM 3.18)
    set(BUILD_TESTING OFF)
    FetchContent_Declare(libsamplerate
        URL https://codeload.github.com/libsndfile/libsamplerate/tar.gz/c96f5e3de9c4488f4e6c97f59f5245f22fda22f7
        URL_HASH SHA256=35ceb3e63eb8884ec802b5be685a9aacf2458c4eb3c0ea38dc18ef1b00648c44)
    FetchContent_MakeAvailable(libsamplerate)
endfunction()
add_resampler()

include_directories(${PROJECT_SOURCE_DIR})
include(cmake/rtl.cmake)
add_library(zdx-net STATIC core/net.cpp)
add_subdirectory(core/kiwi)
target_link_libraries(zdx-kiwi PRIVATE zdx-net)
add_subdirectory(core/ftx)
add_subdirectory(core/js8)
add_subdirectory(core/m17)
add_subdirectory(core/dv)
add_subdirectory(core/cw)
add_subdirectory(core/wspr)
add_subdirectory(core/scope)
add_library(zerodx-core STATIC core/slots.cpp core/iq.cpp core/rtl_usb.cpp core/rtl_tcp.cpp core/spy.cpp
    core/history.cpp core/recording.cpp core/multi.cpp core/signal_id.cpp core/listen_dsp.cpp core/fm.cpp core/listen_bands.cpp core/scan.cpp)
target_link_libraries(zerodx-core
    PRIVATE SampleRate::samplerate ft8codec zdx-net ${RTL_DRIVER} PkgConfig::LIBUSB Threads::Threads PkgConfig::SNDFILE
    PUBLIC zdx-kiwi zdx-ftx zdx-js8 zdx-m17 zdx-dv zdx-cw zdx-wspr zdx-scope)
if(ZDX_BUILD_CLI)
    add_executable(zerodx tools/zerodx.cpp tools/voice.cpp tools/monitor.cpp)
    target_link_libraries(zerodx PRIVATE zerodx-core Threads::Threads PkgConfig::SNDFILE PkgConfig::SDL2 PNG::PNG)
endif()

include(cmake/lvgl.cmake)
FetchContent_Declare(miniaudio
    URL https://codeload.github.com/mackron/miniaudio/tar.gz/f40cf03f80cdb7e741d43e53b7e706e8c1394bcf
    URL_HASH SHA256=412326cf55133404cbfb81ec8974b10149dc68732ce5bdeee8ba9cfc2695d646
    SOURCE_SUBDIR _source_only)
FetchContent_MakeAvailable(miniaudio)
add_library(zdx-reception STATIC core/search.cpp core/directory.cpp core/ranking.cpp
    core/session.cpp core/listen.cpp core/live_multi.cpp core/station.cpp core/schedule.cpp core/hunter.cpp core/airband.cpp core/ndb.cpp core/country.cpp
    src/model/store.cpp src/model/logbook.cpp)
target_link_libraries(zdx-reception PUBLIC zerodx-core SQLite::SQLite3
    PRIVATE PkgConfig::JSONC PkgConfig::CURL PkgConfig::SNDFILE Threads::Threads)
add_library(zdx-hf STATIC core/hf/rtty.cpp core/hf/psk.cpp core/hf/sstv.cpp core/hf/fax.cpp
    core/hf/beacon.cpp core/hf/identify.cpp core/hf/replay.cpp core/hf/sitor.cpp core/hf/dsc.cpp
    core/hf/selcal.cpp core/hf/hfdl.cpp core/hf/hfdl_reports.cpp
    core/wide/replay.cpp core/wide/analog.cpp core/wide/adsb.cpp core/wide/ism.cpp
    core/wide/aprs.cpp core/wide/acars.cpp core/wide/acars_fields.cpp core/wide/ais.cpp core/wide/rs41.cpp
    core/wide/pocsag.cpp core/wide/flex.cpp core/wide/voice.cpp core/wide/ysf.cpp)
target_link_libraries(zdx-hf PUBLIC zdx-reception PRIVATE ft8codec PkgConfig::SNDFILE PkgConfig::JSONC PNG::PNG ${CMAKE_DL_LIBS})
target_compile_definitions(zdx-hf PRIVATE ZDX_HELPER_DIR="$<IF:$<BOOL:${USE_DESKTOP}>,,/usr/lib/zerodx>")
add_library(zdx-audio STATIC src/platform/sound.cpp src/platform/voice_player.cpp)
target_include_directories(zdx-audio PRIVATE ${miniaudio_SOURCE_DIR})
target_link_libraries(zdx-audio PRIVATE zerodx-core ${CMAKE_DL_LIBS} Threads::Threads)
add_library(zdx-hf-cli STATIC tools/hf.cpp)
target_link_libraries(zdx-hf-cli PUBLIC zdx-hf PRIVATE zdx-audio)
if(ZDX_BUILD_CLI)
    target_link_libraries(zerodx PRIVATE zdx-hf-cli)
endif()
add_library(zdx-ui STATIC src/app/radio.cpp src/view/screen.cpp src/viewmodel/controller.cpp
    src/view/intelligence.cpp src/viewmodel/intelligence.cpp
    src/view/listen.cpp src/viewmodel/listen.cpp
    src/view/lab.cpp src/viewmodel/lab.cpp src/view/multi.cpp src/viewmodel/multi.cpp src/reactive/subjects.cpp
    src/platform/system_volume.cpp)
target_link_libraries(zdx-ui PUBLIC zdx-hf zdx-display PRIVATE zdx-audio Threads::Threads PkgConfig::SNDFILE)
target_compile_definitions(zdx-ui PRIVATE ZDX_VERSION="${PROJECT_VERSION}" USE_DESKTOP=$<BOOL:${USE_DESKTOP}>
    ZDX_AIRBAND_PATH="$<IF:$<BOOL:${USE_DESKTOP}>,${PROJECT_SOURCE_DIR}/assets/airband.tsv,/usr/share/zerodx/airband.tsv>"
    ZDX_NDB_PATH="$<IF:$<BOOL:${USE_DESKTOP}>,${PROJECT_SOURCE_DIR}/assets/ndb.tsv,/usr/share/zerodx/ndb.tsv>"
    ZDX_EIBI_PATH="$<IF:$<BOOL:${USE_DESKTOP}>,${PROJECT_SOURCE_DIR}/assets/eibi.tsv,/usr/share/zerodx/eibi.tsv>"
    ZDX_COUNTRIES_PATH="$<IF:$<BOOL:${USE_DESKTOP}>,${PROJECT_SOURCE_DIR}/assets/countries.bin,/usr/share/zerodx/countries.bin>")
add_executable(zerodx-app src/app/main.cpp)
target_link_libraries(zerodx-app PRIVATE zdx-ui zdx-hf-cli)
if(NOT USE_DESKTOP)
    set_target_properties(zerodx-app PROPERTIES OUTPUT_NAME zerodx)
    include(cmake/package.cmake)
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
