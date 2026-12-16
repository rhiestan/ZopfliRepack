configure_file(version.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/zr/version.hpp" @ONLY)

# --- Compression engine ------------------------------------------------------------------
add_library(zrcore STATIC
    core/block_writer.cpp
    core/checksum.cpp
    core/deflate.cpp
    core/fast_deflate.cpp
    core/huffman.cpp
    core/inflate.cpp
    core/block_split.cpp
    core/cost_model.cpp
    core/thread_pool.cpp
    # Highway: compiled once per SIMD target, dispatched at run time
    core/lz77_parse.cpp
    core/matches.cpp
    core/optimal_parse.cpp
)
add_library(zr::core ALIAS zrcore)
target_include_directories(zrcore PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
find_package(Threads REQUIRED)
target_link_libraries(zrcore
    PUBLIC zr::compile_options Threads::Threads
    PRIVATE hwy libdeflate::libdeflate_static)

# --- ZIP container and archive recompression ---------------------------------------------
add_library(zrziplib STATIC
    zip/io.cpp
    zip/recompress.cpp
    zip/zip_format.cpp
)
add_library(zr::zip ALIAS zrziplib)
target_link_libraries(zrziplib PUBLIC zr::core)
if(NOT WIN32)
    # 64-bit file offsets on 32-bit systems
    target_compile_definitions(zrziplib PRIVATE _FILE_OFFSET_BITS=64)
endif()

# --- PNG decoding, filtering and optimisation --------------------------------------------
add_library(zrpnglib STATIC
    png/filter.cpp
    png/filter_simd.cpp  # Highway, per SIMD target
    png/image.cpp
    png/optimize.cpp
    png/png_file.cpp
)
add_library(zr::png ALIAS zrpnglib)
target_link_libraries(zrpnglib PUBLIC zr::core PRIVATE hwy)

# --- Command-line support shared by zrzip and zrpng ---------------------------------------
add_library(zrcli STATIC
    cli/options.cpp
    cli/utf8.cpp
)
add_library(zr::cli ALIAS zrcli)
target_link_libraries(zrcli PUBLIC zr::core)
