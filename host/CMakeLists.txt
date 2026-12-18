# Native build of the portable firmware core: unit tests + PTY simulator.
#   cmake -S host -B host/build && cmake --build host/build && ctest --test-dir host/build
cmake_minimum_required(VERSION 3.16)
project(blekbd_host C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()
add_compile_options(-Wall -Wextra -Werror -Wno-unused-parameter)
option(BLEKBD_SANITIZE "Build with ASan/UBSan" ON)
if(BLEKBD_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

set(CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../firmware/components/kbd_core)
add_library(kbd_core STATIC ${CORE_DIR}/src/frame.c ${CORE_DIR}/src/core.c ${CORE_DIR}/src/led.c)
target_include_directories(kbd_core PUBLIC ${CORE_DIR}/include)

enable_testing()
set(VECTORS ${CMAKE_CURRENT_SOURCE_DIR}/../proto/vectors.txt)

add_executable(test_frame tests/test_frame.c)
target_link_libraries(test_frame kbd_core)
add_test(NAME frame COMMAND test_frame ${VECTORS})

add_executable(test_core tests/test_core.c)
target_link_libraries(test_core kbd_core)
add_test(NAME core COMMAND test_core)

add_executable(blekbd_sim sim/sim.c)
target_link_libraries(blekbd_sim kbd_core)
target_compile_definitions(blekbd_sim PRIVATE BLEKBD_SIM_VERSION="1.0")
