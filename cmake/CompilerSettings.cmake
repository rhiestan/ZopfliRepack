# Compiler settings applied to ZopfliRepack's own targets only (not to dependencies).
add_library(zr_compile_options INTERFACE)
add_library(zr::compile_options ALIAS zr_compile_options)

if(MSVC)
    # Covers cl.exe and clang-cl.
    target_compile_options(zr_compile_options INTERFACE
        /W4 /permissive- /utf-8 /Zc:__cplusplus)
    target_compile_definitions(zr_compile_options INTERFACE
        _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    if(ZR_WARNINGS_AS_ERRORS)
        target_compile_options(zr_compile_options INTERFACE /WX)
    endif()
else()
    target_compile_options(zr_compile_options INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wnon-virtual-dtor)
    if(WIN32)
        # clang.exe (GNU-style driver) targeting the MSVC ABI.
        target_compile_definitions(zr_compile_options INTERFACE
            _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
    if(ZR_WARNINGS_AS_ERRORS)
        target_compile_options(zr_compile_options INTERFACE -Werror)
    endif()
    if(ZR_SANITIZE)
        target_compile_options(zr_compile_options INTERFACE
            -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
        target_link_options(zr_compile_options INTERFACE -fsanitize=address,undefined)
    endif()
    if(ZR_FUZZ_ENGINE STREQUAL "libfuzzer")
        # Coverage feedback for libFuzzer in all of ZopfliRepack's own code.
        target_compile_options(zr_compile_options INTERFACE -fsanitize=fuzzer-no-link)
    endif()
endif()
