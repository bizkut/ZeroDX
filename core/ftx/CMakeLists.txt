# kgoba/ft8_lib (MIT), including its bundled KissFFT.
FetchContent_Declare(ft8lib
    URL https://codeload.github.com/kgoba/ft8_lib/tar.gz/9fec6ca39886edbf96f4f5e71edc76da5074e871
    URL_HASH SHA256=22b5f2f8c8b328e44d34f63a6eeec888bda7e7c62b08e96ba6624503ff582bd8)
FetchContent_MakeAvailable(ft8lib)
set(sources ft8/constants.c ft8/crc.c ft8/decode.c ft8/encode.c ft8/ldpc.c
    ft8/message.c ft8/text.c fft/kiss_fft.c fft/kiss_fftr.c common/monitor.c)
list(TRANSFORM sources PREPEND "${ft8lib_SOURCE_DIR}/")
add_library(ft8codec STATIC ${sources})
target_include_directories(ft8codec PUBLIC ${ft8lib_SOURCE_DIR})
target_compile_definitions(ft8codec PRIVATE HAVE_STPCPY)
# The JS8 modem ships its own KissFFT revision. Keep the two ABIs independent.
foreach(symbol kiss_fft_alloc kiss_fft kiss_fft_stride kiss_fft_cleanup
               kiss_fft_next_fast_size kiss_fftr_alloc kiss_fftr kiss_fftri)
    target_compile_definitions(ft8codec PUBLIC ${symbol}=ftx_${symbol})
endforeach()
target_link_libraries(ft8codec PUBLIC m)
add_library(zdx-ftx STATIC ftx.cpp)
target_link_libraries(zdx-ftx PRIVATE ft8codec)
if(BUILD_TESTING)
    add_executable(ftx-generate ${ft8lib_SOURCE_DIR}/demo/gen_ft8.c ${ft8lib_SOURCE_DIR}/common/wave.c)
    target_link_libraries(ftx-generate PRIVATE ft8codec)
    set(FT8_WAV "${ft8lib_SOURCE_DIR}/test/wav/191111_110115.wav" PARENT_SCOPE)
endif()
