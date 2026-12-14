# ZXDB replies as the Spectrum's records (no ESP-IDF dependencies): an
# ESP-IDF component inside esp32/, a plain static library for the host tests.
set(ZXDB_SRCS jsonwalk.c zxdb.c)

if(ESP_PLATFORM)
    idf_component_register(SRCS ${ZXDB_SRCS} INCLUDE_DIRS include REQUIRES translit)
    return()
endif()

add_library(zxdb STATIC ${ZXDB_SRCS})
target_include_directories(zxdb PUBLIC include)
target_link_libraries(zxdb PUBLIC translit)
