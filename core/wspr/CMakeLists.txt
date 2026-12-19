function(add_wspr_fftw)
    # FFTW's 3.3.10 CMake predates modern policy defaults. Keep the
    # compatibility settings and single-precision options local to this build.
    set(CMAKE_POLICY_VERSION_MINIMUM 3.18)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTS OFF)
    set(ENABLE_FLOAT ON)
    set(ENABLE_LONG_DOUBLE OFF)
    set(ENABLE_QUAD_PRECISION OFF)
    set(ENABLE_THREADS OFF)
    set(ENABLE_OPENMP OFF)
    set(Threads_FOUND FALSE)
    FetchContent_Declare(wspr_fftw
        URL https://deb.debian.org/debian/pool/main/f/fftw3/fftw3_3.3.10.orig.tar.gz
            https://www.fftw.org/fftw-3.3.10.tar.gz
        URL_HASH SHA256=56c932549852cddcfafdab3820b0200c7742675be92179e59e6215b340e26467)
    FetchContent_MakeAvailable(wspr_fftw)
    target_include_directories(fftw3f INTERFACE "$<BUILD_INTERFACE:${wspr_fftw_SOURCE_DIR}/api>")
endfunction()
add_wspr_fftw()

# GPLv3-or-later decoder sources only; no RTL daemon or spot uploads.
find_program(WSPR_PATCH_EXECUTABLE patch REQUIRED)
FetchContent_Declare(rtlsdr_wsprd
    URL https://codeload.github.com/Guenael/rtlsdr-wsprd/tar.gz/1ca9b83dd2562ce9ef2453aacdd5bc3aab982c7d
    URL_HASH SHA256=979437e9eb1a05f55853864d5890e7d20c2a466772311e397bd28db64732fbcc
    PATCH_COMMAND "${WSPR_PATCH_EXECUTABLE}" -p1 -i "${CMAKE_CURRENT_SOURCE_DIR}/wsprd.patch")
FetchContent_MakeAvailable(rtlsdr_wsprd)

set(wsprd_sources wsprd.c fano.c nhash.c tab.c wsprd_utils.c)
list(TRANSFORM wsprd_sources PREPEND "${rtlsdr_wsprd_SOURCE_DIR}/wsprd/")
add_library(zdx-wspr STATIC wspr.cpp ${wsprd_sources})
# Both Codec2 and the WSPR Fano implementation export a C symbol named encode.
set_source_files_properties(${wsprd_sources} PROPERTIES COMPILE_DEFINITIONS "encode=zdx_wspr_encode")
target_include_directories(zdx-wspr PRIVATE "${rtlsdr_wsprd_SOURCE_DIR}/wsprd")
target_link_libraries(zdx-wspr PRIVATE fftw3f Threads::Threads m)

if(BUILD_TESTING)
    # Fetch the original WSJT-X sample without redistributing it in ZeroDX.
    FetchContent_Declare(wspr_recording
        URL https://raw.githubusercontent.com/WSJTX/wsjtx/967c85a6119110788b0df3782cf796485b2cee14/samples/WSPR/150426_0918.wav
        URL_HASH SHA256=0f1e41e6a94fefd3df9efd8234dd6342dfd7e6675700f70e79e69eec955537da
        DOWNLOAD_NO_EXTRACT TRUE)
    FetchContent_MakeAvailable(wspr_recording)
    add_executable(wspr-recording-test wspr_test.cpp)
    target_link_libraries(wspr-recording-test PRIVATE zdx-wspr PkgConfig::SNDFILE)
    add_test(NAME wspr-recording COMMAND wspr-recording-test "${wspr_recording_SOURCE_DIR}/150426_0918.wav")
endif()
