# Developer tools (not installed).
add_executable(zrbench zrbench.cpp)
target_link_libraries(zrbench PRIVATE zr::cli)
