cmake_minimum_required(VERSION 3.20)
project(gta5psvr LANGUAGES CXX)

# PC build of the SDK-free logic and its tests. The PS4 plugin is built by the Makefile.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(probe_tests tests/test_probe.cpp src/core/probe.cpp)
target_include_directories(probe_tests PRIVATE src/core)

if(MSVC)
    target_compile_options(probe_tests PRIVATE /W4)
else()
    target_compile_options(probe_tests PRIVATE -Wall -Wextra -Wshadow)
endif()

enable_testing()
add_test(NAME probe_tests COMMAND probe_tests)
