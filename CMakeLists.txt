cmake_minimum_required(VERSION 3.21)

project(ZopfliRepack
    VERSION 0.1.0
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

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(CompilerSettings)
include(Dependencies)

add_subdirectory(src)
add_subdirectory(apps)
add_subdirectory(tools)

if(ZR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
