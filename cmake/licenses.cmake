# License texts of everything the package contains, installed to
# /usr/share/doc/zerodx/licenses (see THIRD_PARTY.md). Upstream files come
# from the fetched sources; asn1c and kiss_fft carry their notices in source
# headers only, so their texts live in licenses/.
# Source dirs are set in the subdirectories that fetched each dependency.
include(FetchContent)
foreach(dep lvgl miniaudio ft8lib libsamplerate rtlsdr rtlsdr_wsprd wspr_fftw mbelib_neo libm17 codec2)
    FetchContent_GetProperties(${dep} SOURCE_DIR zdx_src_${dep})
endforeach()
set(zdx_licenses
    "${zdx_src_lvgl}/LICENCE.txt" lvgl-MIT.txt
    "${zdx_src_miniaudio}/LICENSE" miniaudio-Unlicense-MIT-0.txt
    "${zdx_src_ft8lib}/LICENSE" ft8_lib-MIT.txt
    "${PROJECT_SOURCE_DIR}/licenses/kissfft-BSD-3-Clause.txt" kissfft-BSD-3-Clause.txt
    "${zdx_src_libsamplerate}/COPYING" libsamplerate-BSD-2-Clause.txt
    "${zdx_src_rtlsdr}/COPYING" rtl-sdr-GPL-2.0.txt
    "${zdx_src_rtlsdr_wsprd}/LICENSE" rtlsdr-wsprd-GPL-3.0.txt
    "${zdx_src_wspr_fftw}/COPYING" fftw-GPL-2.0.txt
    "${zdx_src_mbelib_neo}/LICENSE" mbelib-neo-GPL-2.0.txt
    "${zdx_src_libm17}/LICENSE" libm17-GPL-2.0.txt
    "${zdx_src_codec2}/COPYING" codec2-LGPL-2.1.txt
    "${ZDX_HFDL_SOURCES}/zdx_libacars/LICENSE.md" libacars-MIT.txt
    "${PROJECT_SOURCE_DIR}/licenses/asn1c-BSD-2-Clause.txt" asn1c-BSD-2-Clause.txt
    "${ZDX_HFDL_SOURCES}/zdx_dumphfdl/LICENSE" dumphfdl-GPL-3.0.txt
    /usr/share/doc/libliquid1/copyright liquid-dsp-debian-copyright.txt
    /usr/share/doc/libfec0/copyright libfec-debian-copyright.txt)
# DSDcc (GPL-3.0) and gfsk8-modem-clean (GPL-3.0) ship no separate text; the
# GPL-3.0 is the package's own copyright file.
while(zdx_licenses)
    list(POP_FRONT zdx_licenses file name)
    if(NOT EXISTS "${file}" AND NOT file MATCHES "^${PROJECT_BINARY_DIR}/hfdl-src/")
        message(FATAL_ERROR "License text missing for ${name}: ${file}")
    endif()
    install(FILES "${file}" RENAME "${name}" DESTINATION share/doc/zerodx/licenses COMPONENT ZeroDXRuntime)
endwhile()
