# Fuzz targets. With ZR_FUZZ_ENGINE=libfuzzer (Clang) they are libFuzzer
# programs; otherwise a small driver replays files through them, and CTest
# runs every target on its seed corpus and its regression inputs.
set(ZR_FUZZ_TARGETS png zip deflate)

foreach(name IN LISTS ZR_FUZZ_TARGETS)
    set(target fuzz_${name})
    add_executable(${target} fuzz_${name}.cpp)
    target_link_libraries(${target} PRIVATE zr::core zr::zip zr::png)
    if(ZR_FUZZ_ENGINE STREQUAL "libfuzzer")
        target_link_options(${target} PRIVATE -fsanitize=fuzzer)
    else()
        target_sources(${target} PRIVATE standalone_main.cpp)
    endif()

    set(inputs ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name})
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/regressions/${name})
        list(APPEND inputs ${CMAKE_CURRENT_SOURCE_DIR}/regressions/${name})
    endif()
    if(ZR_FUZZ_ENGINE STREQUAL "libfuzzer")
        # -runs=0 only executes the given inputs.
        add_test(NAME ${target}_replay COMMAND ${target} -runs=0 ${inputs})
    else()
        add_test(NAME ${target}_replay COMMAND ${target} ${inputs})
    endif()
endforeach()
