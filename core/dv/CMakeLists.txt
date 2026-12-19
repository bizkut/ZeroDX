# Override with -DFETCHCONTENT_SOURCE_DIR_MBELIB_NEO=/path/to/mbelib-neo.
FetchContent_Declare(mbelib_neo
    URL https://codeload.github.com/arancormonk/mbelib-neo/tar.gz/2c67e24173963651e8e237c2032fa6c9714bbd9d
    URL_HASH SHA256=2433e5cea256ae57be4db24014f5da6e191cec03ae77b10683bffe14613f9e45
    SOURCE_SUBDIR _source_only)
FetchContent_MakeAvailable(mbelib_neo)
set(MBELIB_BUILD_TESTS OFF)
set(MBELIB_BUILD_EXAMPLES OFF)
set(MBELIB_ENABLE_NATIVE OFF)
add_subdirectory("${mbelib_neo_SOURCE_DIR}" "${mbelib_neo_BINARY_DIR}" EXCLUDE_FROM_ALL)

# Use DSDcc's error-correction primitives and its recorded discriminator samples.
# Do not link its legacy libmbe adapter.
FetchContent_Declare(dsdcc
    URL https://codeload.github.com/f4exb/dsdcc/tar.gz/f27b32d2df131ae3a376fe72d3fb880ae1f9ede1
    URL_HASH SHA256=fd6376261c2253a96c5b4c6664202b8e6429d0c889ee784b6d808696a2f878df
    SOURCE_SUBDIR _source_only)
FetchContent_MakeAvailable(dsdcc)
add_library(zdx-dv STATIC ambe.cpp dmr.cpp dstar.cpp ${dsdcc_SOURCE_DIR}/fec.cpp)
target_include_directories(zdx-dv PRIVATE ${dsdcc_SOURCE_DIR})
target_link_libraries(zdx-dv PRIVATE mbe_neo::mbe_static)
set(DV_SAMPLES "${dsdcc_SOURCE_DIR}/samples" PARENT_SCOPE)
