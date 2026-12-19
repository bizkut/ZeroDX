# HFDL helper bundled with the Cardputer package: dumphfdl and its libacars,
# built from pinned releases and installed privately under /usr/lib/zerodx
# (dumphfdl finds libacars through RUNPATH $ORIGIN). Both are GPL-3.0.
# Build dependencies (Debian 13): libliquid-dev libfftw3-dev libglib2.0-dev
# libconfig++-dev libxml2-dev libjansson-dev zlib1g-dev.
include(ExternalProject)
set(ZDX_HFDL_PREFIX "${PROJECT_BINARY_DIR}/hfdl")
set(ZDX_HFDL_SOURCES "${PROJECT_BINARY_DIR}/hfdl-src")

ExternalProject_Add(zdx_libacars
    SOURCE_DIR ${ZDX_HFDL_SOURCES}/zdx_libacars
    URL https://codeload.github.com/szpajder/libacars/tar.gz/refs/tags/v2.2.3
    URL_HASH SHA256=8539cc9570e43b1a9257bf33c724cb9b2825c034d43e81f2cfef21bb96a52a86
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=${ZDX_HFDL_PREFIX} -DCMAKE_INSTALL_LIBDIR=lib
    BUILD_BYPRODUCTS ${ZDX_HFDL_PREFIX}/lib/libacars-2.so.2)

ExternalProject_Add(zdx_dumphfdl
    SOURCE_DIR ${ZDX_HFDL_SOURCES}/zdx_dumphfdl
    URL https://codeload.github.com/szpajder/dumphfdl/tar.gz/refs/tags/v1.7.0
    URL_HASH SHA256=56b091e5e3f8c3b87c91f63cbd3a15fc6c318b297e30f89b77dbaae5991f2d7a
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    DEPENDS zdx_libacars
    # Input only from ZeroDX's pipe: no SDR drivers, databases or network outputs.
    CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=${ZDX_HFDL_PREFIX}
        -DCMAKE_PREFIX_PATH=${ZDX_HFDL_PREFIX} -DSOAPYSDR=FALSE -DSQLITE=FALSE -DZMQ=FALSE
        -DETSY_STATSD=FALSE -DKAFKA=FALSE -DPROFILING=FALSE
        -DCMAKE_INSTALL_RPATH=$ORIGIN -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON
        # DT_RPATH, unlike RUNPATH, also serves libliquid's own libfec lookup.
        -DCMAKE_EXE_LINKER_FLAGS=-Wl,--disable-new-dtags
    BUILD_BYPRODUCTS ${ZDX_HFDL_PREFIX}/bin/dumphfdl)

add_dependencies(zerodx-app zdx_dumphfdl) # the package build builds the app target
install(PROGRAMS "${ZDX_HFDL_PREFIX}/bin/dumphfdl" DESTINATION lib/zerodx COMPONENT ZeroDXRuntime)
install(FILES "${ZDX_HFDL_PREFIX}/lib/libacars-2.so.2" DESTINATION lib/zerodx COMPONENT ZeroDXRuntime)
# liquid-dsp (MIT) and libfec (LGPL) are not installed on the Cardputer image:
# ship the build system's copies beside dumphfdl rather than depend on them.
foreach(lib liquid.so.1 fec.so.0)
    find_file(ZDX_LIB_${lib} lib${lib} PATHS /usr/lib/aarch64-linux-gnu NO_DEFAULT_PATH REQUIRED)
    file(REAL_PATH "${ZDX_LIB_${lib}}" real)
    install(FILES "${real}" RENAME lib${lib} DESTINATION lib/zerodx COMPONENT ZeroDXRuntime)
endforeach()
