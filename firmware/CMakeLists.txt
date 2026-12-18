# HIDWarp firmware (ESP32-C6, ESP-IDF v6.0.x)
#   . ../tools/env.sh && idf.py build flash
cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "0.1.0")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(hidwarp)
