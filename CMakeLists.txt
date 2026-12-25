cmake_minimum_required(VERSION 3.20)
project(gta5psvr LANGUAGES CXX)

# PC build of the SDK-free logic and its tests. The PS4 plugin is built by the Makefile.
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(probe_tests tests/test_probe.cpp src/core/probe.cpp)
target_include_directories(probe_tests PRIVATE src/core)

if(MSVC)
    target_compile_options(probe_tests PRIVATE /W4)
else()
    target_compile_options(probe_tests PRIVATE -Wall -Wextra -Wshadow)
endif()

set(PICTURE_SOURCES src/core/rotation.cpp src/core/gpu.cpp src/core/flip_queue.cpp src/core/frame_mark.cpp
    src/core/head_look.cpp)
add_executable(picture_tests tests/test_picture.cpp ${PICTURE_SOURCES})
target_include_directories(picture_tests PRIVATE src/core)
target_compile_options(picture_tests PRIVATE -Wall -Wextra -Wshadow)  # x87 inline assembly: GCC or Clang only

enable_testing()
add_test(NAME probe_tests COMMAND probe_tests)
add_test(NAME picture_tests COMMAND picture_tests)

# Runs the compiled PS4 plugin itself against a fake console:  ./fake_ps4 ../out/gta5psvr.elf
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    find_package(Threads REQUIRED)
    add_executable(fake_ps4 tests/fake_ps4/main.cpp tests/fake_ps4/fake_console.cpp tests/fake_ps4/fake_game.cpp
        tests/fake_ps4/elf_image.cpp src/core/rotation.cpp)
    target_include_directories(fake_ps4 PRIVATE src/core)
    target_link_libraries(fake_ps4 PRIVATE Threads::Threads)
    # The plugin redirects some of the stand-in system functions, which are aligned on a PS4.
    target_compile_options(fake_ps4 PRIVATE -Wall -Wextra -falign-functions=16)
endif()
