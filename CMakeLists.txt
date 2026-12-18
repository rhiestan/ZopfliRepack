cmake_minimum_required(VERSION 3.21)

project(ZopfliRepack
    VERSION 0.1.1
    DESCRIPTION "Zopfli-class recompression of ZIP and PNG files"
    HOMEPAGE_URL "https://github.com/rhiestan/ZopfliRepack"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(ZR_BUILD_TESTS "Build the unit tests" ${PROJECT_IS_TOP_LEVEL})
option(ZR_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(ZR_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer (GCC/Clang)" OFF)
option(ZR_BUILD_FUZZERS "Build the fuzz targets (see fuzz/README.md)" ${ZR_BUILD_TESTS})
set(ZR_FUZZ_ENGINE "standalone" CACHE STRING
    "Fuzz target driver: standalone (replays files) or libfuzzer (Clang)")
set_property(CACHE ZR_FUZZ_ENGINE PROPERTY STRINGS standalone libfuzzer)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(CompilerSettings)
include(Dependencies)

add_subdirectory(src)
add_subdirectory(apps)
add_subdirectory(tools)

if(ZR_BUILD_TESTS OR ZR_BUILD_FUZZERS)
    enable_testing()
endif()
if(ZR_BUILD_TESTS)
    add_subdirectory(tests)
endif()
if(ZR_BUILD_FUZZERS)
    add_subdirectory(fuzz)
endif()
