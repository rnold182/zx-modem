# 48K snapshots loaded through the tape link (no ESP-IDF dependencies): an
# ESP-IDF component inside esp32/, a plain static library for the host tests.
if(ESP_PLATFORM)
    idf_component_register(SRCS snap.c INCLUDE_DIRS include)
    return()
endif()

add_library(snap STATIC snap.c)
target_include_directories(snap PUBLIC include)
