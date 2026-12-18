# hidwarp-tray, C++ edition. Build from a Visual Studio x64 developer shell (or build.cmd):
#   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
cmake_minimum_required(VERSION 3.25)
project(hidwarp_tray VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # static CRT: one exe
add_compile_options(/W4 /utf-8 /permissive- /EHsc)
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)

# Framing (COBS + CRC) and protocol constants, shared with the firmware.
set(KBD_CORE ${CMAKE_CURRENT_SOURCE_DIR}/../firmware/components/kbd_core)
add_library(core STATIC
    src/scancode.cpp src/engine.cpp src/icon.cpp src/log.cpp
    src/proto.cpp src/device.cpp src/worker.cpp
    ${KBD_CORE}/src/frame.c)
target_include_directories(core PUBLIC src ${KBD_CORE}/include)

# Writes the exe icon (all sizes) from the same artwork as the tray icon.
add_executable(mkico tools/mkico.cpp)
target_link_libraries(mkico core)
set(ICO ${CMAKE_CURRENT_BINARY_DIR}/hidwarp.ico)
add_custom_command(OUTPUT ${ICO} COMMAND mkico ${ICO} DEPENDS mkico)

add_executable(hidwarp-tray WIN32
    src/win/app.cpp src/win/hook.cpp src/win/overlay.cpp src/win/pair.cpp src/win/sys.cpp
    src/win/serial.cpp res/app.rc res/hidwarp-tray.manifest ${ICO})
target_include_directories(hidwarp-tray PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(hidwarp-tray core setupapi wtsapi32 comctl32)
add_executable(tests tests/main.cpp tests/test_logic.cpp tests/test_worker.cpp)
target_link_libraries(tests core)
