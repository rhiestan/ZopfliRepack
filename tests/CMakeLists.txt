add_executable(zr_tests
    test_main.cpp
    test_bit_writer.cpp
    test_cli.cpp
    test_deflate.cpp
    test_engine.cpp
    test_huffman.cpp
    test_simd.cpp
    test_tables.cpp
)
target_link_libraries(zr_tests PRIVATE zr::core zr::cli hwy doctest::doctest)
add_test(NAME unit_tests COMMAND zr_tests)

# Smoke tests of the command-line tools.
foreach(tool IN ITEMS zrzip zrpng)
    add_test(NAME ${tool}_version COMMAND ${tool} --version)
    add_test(NAME ${tool}_help COMMAND ${tool} --help)
    add_test(NAME ${tool}_no_input COMMAND ${tool})
    set_tests_properties(${tool}_no_input PROPERTIES WILL_FAIL TRUE)
    add_test(NAME ${tool}_bad_option COMMAND ${tool} --bogus x)
    set_tests_properties(${tool}_bad_option PROPERTIES WILL_FAIL TRUE)
endforeach()
