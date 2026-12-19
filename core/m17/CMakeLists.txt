# Use -DFETCHCONTENT_SOURCE_DIR_LIBM17=/absolute/path/to/libm17 for a local checkout.
set(BUILD_SHARED_LIB OFF)
set(BUILD_STATIC_LIB ON)
set(CMAKE_DISABLE_FIND_PACKAGE_unity ON)
FetchContent_Declare(libm17
    URL https://codeload.github.com/M17-Project/libm17/tar.gz/c749bb409c624baf3c189156c1c930630e981db1
    URL_HASH SHA256=7b528c50021798205cf7b6a2fa90742597f8051fb7ebafcc7d3391b4f7f0cb4d)
FetchContent_MakeAvailable(libm17)

# Only build Codec2 and its codebook generator, not the FreeDV tools.
FetchContent_Declare(codec2
    URL https://codeload.github.com/drowe67/codec2/tar.gz/06d4c11e699b0351765f10398abb4f663a984f36
    URL_HASH SHA256=5acededfae3cc2ca92d99d03166acae02c3b4062b125a80d394c6e873a768edb
    SOURCE_SUBDIR _skip_tools)
FetchContent_MakeAvailable(codec2)
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(${codec2_SOURCE_DIR} ${codec2_BINARY_DIR} EXCLUDE_FROM_ALL)
target_include_directories(codec2 INTERFACE "$<BUILD_INTERFACE:${codec2_BINARY_DIR}>")
# Avoid binding to JS8's different copy of KissFFT in the same executable.
foreach(symbol kiss_fft_alloc kiss_fft kiss_fft_stride kiss_fft_cleanup
               kiss_fft_next_fast_size kiss_fftr_alloc kiss_fftr kiss_fftri)
    target_compile_definitions(codec2 PRIVATE ${symbol}=c2_${symbol})
endforeach()

add_library(zdx-m17 STATIC receiver.cpp)
target_link_libraries(zdx-m17 PRIVATE m17-static codec2)
if(BUILD_TESTING)
    add_executable(m17-fixture fixture.cpp)
    target_link_libraries(m17-fixture PRIVATE codec2 m17-static PkgConfig::SNDFILE)
endif()
