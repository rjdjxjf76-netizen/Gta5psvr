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

# Runs the compiled PS4 plugin itself against a fake console:  ./fake_ps4 ../out/gta5psvr.elf
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    find_package(Threads REQUIRED)
    add_executable(fake_ps4 tests/fake_ps4/main.cpp tests/fake_ps4/fake_console.cpp tests/fake_ps4/elf_image.cpp)
    target_link_libraries(fake_ps4 PRIVATE Threads::Threads)
    target_compile_options(fake_ps4 PRIVATE -Wall -Wextra)
endif()
