# Third-party dependencies, fetched at configure time and pinned by hash.
# To build offline, point FETCHCONTENT_SOURCE_DIR_<NAME> at a local checkout,
# e.g. -DFETCHCONTENT_SOURCE_DIR_HIGHWAY=/path/to/highway.
include(FetchContent)

if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)  # Extracted files get the extraction time stamp.
endif()

# Marks a dependency's include directories as SYSTEM so that our strict warning
# flags do not apply to its headers.
function(zr_mark_includes_system target)
    get_target_property(dirs ${target} INTERFACE_INCLUDE_DIRECTORIES)
    if(dirs)
        set_target_properties(${target} PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${dirs}")
    endif()
endfunction()

# --- libdeflate (MIT): decompression for verification, CRC-32, Adler-32 ----------------------
set(LIBDEFLATE_BUILD_STATIC_LIB ON CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_GZIP OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_GZIP_SUPPORT ON CACHE BOOL "" FORCE)  # provides CRC-32
set(LIBDEFLATE_COMPRESSION_SUPPORT ON CACHE BOOL "" FORCE)  # fast size estimates (zrpng)
set(LIBDEFLATE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(libdeflate
    URL https://github.com/ebiggers/libdeflate/archive/refs/tags/v1.27.tar.gz
    URL_HASH SHA256=ba2050017be82bac2b18b0bb0e27f1991fc2365cbe5ad5582e05371c617ab1cb)

# --- Google Highway (Apache-2.0 / BSD-3-Clause): SIMD with runtime dispatch ---------------
set(HWY_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_CONTRIB OFF CACHE BOOL "" FORCE)
set(HWY_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(HWY_FORCE_STATIC_LIBS ON CACHE BOOL "" FORCE)
FetchContent_Declare(highway
    URL https://github.com/google/highway/archive/refs/tags/1.4.0.tar.gz
    URL_HASH SHA256=e72241ac9524bb653ae52ced768b508045d4438726a303f10181a38f764a453c)

# Both projects declare an old CMake minimum, which would make them ignore
# CMAKE_MSVC_RUNTIME_LIBRARY (static runtime in release packages).
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
FetchContent_MakeAvailable(libdeflate highway)
zr_mark_includes_system(libdeflate_static)
zr_mark_includes_system(hwy)

# --- doctest (MIT): unit tests only --------------------------------------------------------
if(ZR_BUILD_TESTS)
    set(DOCTEST_WITH_TESTS OFF CACHE BOOL "" FORCE)
    set(DOCTEST_NO_INSTALL ON CACHE BOOL "" FORCE)
    FetchContent_Declare(doctest
        URL https://github.com/doctest/doctest/archive/refs/tags/v2.5.3.tar.gz
        URL_HASH SHA256=174ebc4e769928959614789c5b4e9c3d0a0f81a62bb608756b127bfebfb21331)
    FetchContent_MakeAvailable(doctest)
    zr_mark_includes_system(doctest)
endif()
