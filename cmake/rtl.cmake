pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
pkg_check_modules(RTLSDR QUIET IMPORTED_TARGET librtlsdr)
if(TARGET PkgConfig::RTLSDR)
    set(RTL_DRIVER PkgConfig::RTLSDR)
else()
    # Build the driver only, without the upstream servers or utilities. Do not
    # install system udev rules. Linux claims RTL2832U dongles as DVB-T tuners
    # (dvb_usb_rtl28xxu); detach that driver while open and reattach it on close.
    FetchContent_Declare(rtlsdr
        URL https://codeload.github.com/osmocom/rtl-sdr/tar.gz/797f8143266d983c56d8f35d2d442527529dd8a5
        URL_HASH SHA256=6c31a5d92554959ea3e5b9bf5ba97d1a96561d397fa66a881bf88276a0e3abde
        SOURCE_SUBDIR _source_only)
    FetchContent_MakeAvailable(rtlsdr)
    set(rtl_sources librtlsdr.c tuner_e4k.c tuner_fc0012.c tuner_fc0013.c tuner_fc2580.c tuner_r82xx.c)
    list(TRANSFORM rtl_sources PREPEND "${rtlsdr_SOURCE_DIR}/src/")
    add_library(rtl-driver STATIC ${rtl_sources})
    target_include_directories(rtl-driver PUBLIC "${rtlsdr_SOURCE_DIR}/include")
    target_compile_definitions(rtl-driver PUBLIC rtlsdr_STATIC PRIVATE DETACH_KERNEL_DRIVER=1)
    target_link_libraries(rtl-driver PRIVATE PkgConfig::LIBUSB Threads::Threads m)
    set(RTL_DRIVER rtl-driver)
endif()
