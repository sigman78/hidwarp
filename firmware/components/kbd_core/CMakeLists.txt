# Portable core (no ESP-IDF APIs). Also built natively by host/CMakeLists.txt.
idf_component_register(
    SRCS "src/frame.c" "src/core.c" "src/led.c"
    INCLUDE_DIRS "include")
