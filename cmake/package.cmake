# Debian 13 / Cardputer Zero native install layout. Keep dependency install
# rules out of the .deb even when a fetched project defines them.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_CROSSCOMPILING
   OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    message(FATAL_ERROR "ZeroDX Debian packaging requires native ARM64 Linux (use cp0-native).")
endif()

set(APP_MAINTAINER "" CACHE STRING "Debian package maintainer (name and email)")
if(NOT APP_MAINTAINER)
    execute_process(
        COMMAND git config --get user.email
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        OUTPUT_VARIABLE maintainer_email
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(maintainer_email)
        set(APP_MAINTAINER "ZeroDX Developers <${maintainer_email}>")
    else()
        message(FATAL_ERROR "Set -DAPP_MAINTAINER='ZeroDX Developers <your email>' or configure git user.email.")
    endif()
endif()

# Informational only: the launcher/package does not grant USB device access.
file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/generated/package/permissions.json" CONTENT [=[{
  "camera": false,
  "microphone": false,
  "imu": false,
  "network": true,
  "additional_hardware": true,
  "background_service": false,
  "external_display": false
}
]=])

include("${CMAKE_CURRENT_LIST_DIR}/dumphfdl.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/licenses.cmake")
install(TARGETS zerodx-app RUNTIME DESTINATION bin COMPONENT ZeroDXRuntime)
install(FILES "${CMAKE_CURRENT_LIST_DIR}/zerodx.desktop"
    DESTINATION share/APPLaunch/applications COMPONENT ZeroDXRuntime)
install(FILES
    "${PROJECT_SOURCE_DIR}/assets/zerodx.png"
    "${PROJECT_SOURCE_DIR}/assets/zerodx_100.png"
    "${PROJECT_SOURCE_DIR}/assets/zerodx_80.png"
    DESTINATION share/APPLaunch/share/images COMPONENT ZeroDXRuntime)
install(FILES "${PROJECT_BINARY_DIR}/generated/package/permissions.json"
    "${PROJECT_SOURCE_DIR}/assets/airband.tsv"
    "${PROJECT_SOURCE_DIR}/assets/ndb.tsv"
    "${PROJECT_SOURCE_DIR}/assets/eibi.tsv"
    "${PROJECT_SOURCE_DIR}/assets/countries.bin"
    DESTINATION share/zerodx COMPONENT ZeroDXRuntime)
# Debian notices: the GPL text and the third-party inventory.
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" RENAME copyright DESTINATION share/doc/zerodx COMPONENT ZeroDXRuntime)
install(FILES "${PROJECT_SOURCE_DIR}/THIRD_PARTY.md" DESTINATION share/doc/zerodx COMPONENT ZeroDXRuntime)

set(APP_DEBIAN_REVISION "rev1" CACHE STRING "Debian package revision")
set(CPACK_GENERATOR "DEB")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_PACKAGE_DIRECTORY "${PROJECT_SOURCE_DIR}/dist")
set(CPACK_INSTALL_CMAKE_PROJECTS "${PROJECT_BINARY_DIR};${PROJECT_NAME};ZeroDXRuntime;/")
set(CPACK_PACKAGE_NAME "${PROJECT_NAME}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Receive-only digital modes, listening and scanners for Cardputer Zero")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/bizkut/ZeroDX")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "ZeroDX_${PROJECT_VERSION}_${APP_DEBIAN_REVISION}_arm64")
set(CPACK_DEBIAN_PACKAGE_NAME "${PROJECT_NAME}")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${APP_MAINTAINER}")
set(CPACK_DEBIAN_PACKAGE_RELEASE "${APP_DEBIAN_REVISION}")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "arm64")
set(CPACK_DEBIAN_PACKAGE_SECTION "hamradio")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
# The RTL driver is bundled statically; miniaudio loads ALSA at runtime.
# The second line is for the bundled dumphfdl (HFDL); its libacars, liquid-dsp
# and libfec are shipped in /usr/lib/zerodx.
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6, libstdc++6, libgcc-s1, libusb-1.0-0, libpng16-16t64, libcurl4t64, libsqlite3-0, libjson-c5, libsndfile1, libasound2t64, \
libfftw3-single3, libglib2.0-0t64, libconfig++11, libxml2, libjansson4, zlib1g")
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION TRUE)
include(CPack)
