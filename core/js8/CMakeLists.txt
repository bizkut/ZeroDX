include(FetchContent)

# Upstream expects a standalone build; select only the modem's translation units.
FetchContent_Declare(gfsk8modem_clean
    URL https://codeload.github.com/jfrancis42/gfsk8-modem-clean/tar.gz/bd6457e0bd4c3a10e74d1c1aaa5e86f67565168a
    URL_HASH SHA256=dcf2af7155389c6741aed4c7ab4cee59a05a49cf546e6267e61cb46238f67b13
    SOURCE_SUBDIR _zdx_no_cmake
)
FetchContent_MakeAvailable(gfsk8modem_clean)
set(ZDX_JS8_SOURCE_DIR "${gfsk8modem_clean_SOURCE_DIR}")

# std::round isn't constexpr in C++20 (notably on AppleClang). The two
# positive FFT bin indices have the same rounding rule as truncation after +0.5.
file(READ "${ZDX_JS8_SOURCE_DIR}/src/JS8.cpp" js8_source)
foreach(bound MIN MAX)
    string(REPLACE "round(BASELINE_${bound} / Mode::DF)"
        "BASELINE_${bound} / Mode::DF + 0.5" js8_source "${js8_source}")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/JS8_dsp.cpp" CONTENT "${js8_source}" @ONLY)

add_library(zdx-js8 STATIC
    js8.cpp
    ${ZDX_JS8_SOURCE_DIR}/src/api.cpp
    ${ZDX_JS8_SOURCE_DIR}/src/DecodedText.cpp
    ${ZDX_JS8_SOURCE_DIR}/src/FrequencyTracker.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/JS8_dsp.cpp
    ${ZDX_JS8_SOURCE_DIR}/src/JS8Submode.cpp
    ${ZDX_JS8_SOURCE_DIR}/src/JSC.cpp
    ${ZDX_JS8_SOURCE_DIR}/src/JSC_list.cpp
    ${ZDX_JS8_SOURCE_DIR}/src/JSC_map.cpp
    ${ZDX_JS8_SOURCE_DIR}/src/Varicode.cpp
    ${ZDX_JS8_SOURCE_DIR}/vendor/kissfft/kiss_fft.c
    ${ZDX_JS8_SOURCE_DIR}/vendor/kissfft/kiss_fftr.c
)

target_include_directories(zdx-js8
    PUBLIC ${PROJECT_SOURCE_DIR}
    PRIVATE
        ${ZDX_JS8_SOURCE_DIR}/include
        ${ZDX_JS8_SOURCE_DIR}/src
        ${ZDX_JS8_SOURCE_DIR}/vendor
)
target_compile_features(zdx-js8 PUBLIC cxx_std_20)
target_link_libraries(zdx-js8 PRIVATE Threads::Threads)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(zdx-js8 PRIVATE m)
endif()


if(BUILD_TESTING)
    add_executable(zdx-js8-known-answer-test js8_known_answer_test.cpp)
    target_link_libraries(zdx-js8-known-answer-test PRIVATE zdx-js8)
    target_include_directories(zdx-js8-known-answer-test PRIVATE
        ${ZDX_JS8_SOURCE_DIR}/include
        ${ZDX_JS8_SOURCE_DIR}/src
    )
    target_compile_definitions(zdx-js8-known-answer-test PRIVATE
        JS8_KNOWN_ANSWER_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/known_answer_wo7i.tones"
    )
    add_test(NAME zdx-js8-known-answer COMMAND zdx-js8-known-answer-test)
    set_tests_properties(zdx-js8-known-answer PROPERTIES TIMEOUT 120)
endif()
