idf_component_register(SRCS "main.c" "led.c" "link.c" "netmgr.c" "fetch.c" "apps.c" "svc_http.c" "svc_tape.c" "svc_zxdb.c"
                       INCLUDE_DIRS "."
                       REQUIRES tape tapeio translit zxdb snap esp_driver_gpio esp_driver_rmt esp_timer
                                esp_wifi esp_netif esp_event nvs_flash lwip
                                esp_http_client mbedtls esp_partition)

# The Spectrum side, assembled here and embedded in the firmware:
#  - the ZX MODEM menu (zx/menu) as a tape image, _binary_zxmenu_tap_* (PLAY held
#    2-5 s), and its code alone, _binary_zxmenu_bin_*
#  - the fast start (zx/boot), _binary_zxboot_tap_*: PLAY sends it, then zxmenu.bin fast
#  - the apps (apps/*), _binary_<name>_bin_*; system O <id> sends one (apps.c)
#  - the snapshot loader stub (zx/snap), _binary_snapstub_bin_* (svc_tape.c)
# Apps build against sdk/ only (the API contract), never against the menu.
set(REPO_DIR ${CMAKE_CURRENT_LIST_DIR}/../..)
set(ZX_DIR ${REPO_DIR}/zx)
set(SDK_DIR ${REPO_DIR}/sdk)
find_program(SJASMPLUS sjasmplus
             HINTS $ENV{LOCALAPPDATA}/Programs/sjasmplus/sjasmplus-1.24.0.win)
if(NOT SJASMPLUS)
    message(FATAL_ERROR "sjasmplus not found: install it (see README) to build the menu")
endif()
set(ZX_OUT ${CMAKE_CURRENT_BINARY_DIR})
set(MENU_TAP ${ZX_OUT}/zxmenu.tap)
set(MENU_BIN ${ZX_OUT}/zxmenu.bin)
set(BOOT_TAP ${ZX_OUT}/zxboot.tap)
set(WIFI_BIN ${ZX_OUT}/wifisetup.bin)
set(VVV_BIN ${ZX_OUT}/vvv.bin)
set(VVV_DIR ${REPO_DIR}/apps/zx-vvv/zx)
set(LINKTEST_BIN ${ZX_OUT}/linktest.bin)
set(LINKTEST_DIR ${REPO_DIR}/apps/linktest)
set(ZXDB_BIN ${ZX_OUT}/zxdb.bin)
set(SNAPSTUB_BIN ${ZX_OUT}/snapstub.bin)
file(GLOB ZX_LIB_SRCS ${ZX_DIR}/lib/*.asm ${SDK_DIR}/*.inc)
file(GLOB VVV_SRCS ${VVV_DIR}/*.asm)
add_custom_command(
    OUTPUT ${MENU_TAP} ${MENU_BIN}
    COMMAND ${SJASMPLUS} --nologo --inc=${ZX_DIR}/lib --inc=${SDK_DIR} ${ZX_DIR}/menu/main.asm
    WORKING_DIRECTORY ${ZX_OUT}
    DEPENDS ${ZX_DIR}/menu/main.asm ${ZX_LIB_SRCS}
    COMMENT "Assembling zx/menu -> zxmenu.tap"
    VERBATIM)
add_custom_command(
    OUTPUT ${BOOT_TAP}
    COMMAND ${SJASMPLUS} --nologo --inc=${ZX_DIR}/lib ${ZX_DIR}/boot/boot.asm
    WORKING_DIRECTORY ${ZX_OUT}
    DEPENDS ${ZX_DIR}/boot/boot.asm ${MENU_BIN} ${ZX_LIB_SRCS}
    COMMENT "Assembling zx/boot -> zxboot.tap"
    VERBATIM)
add_custom_command(
    OUTPUT ${WIFI_BIN}
    COMMAND ${SJASMPLUS} --nologo --inc=${SDK_DIR} ${REPO_DIR}/apps/wifisetup/wifisetup.asm
    WORKING_DIRECTORY ${ZX_OUT}
    DEPENDS ${REPO_DIR}/apps/wifisetup/wifisetup.asm ${ZX_LIB_SRCS}
    COMMENT "Assembling apps/wifisetup -> wifisetup.bin"
    VERBATIM)
add_custom_command(
    OUTPUT ${VVV_BIN}
    COMMAND ${SJASMPLUS} --nologo --inc=${SDK_DIR} --inc=${VVV_DIR} ${VVV_DIR}/vvv.asm
    WORKING_DIRECTORY ${ZX_OUT}
    DEPENDS ${VVV_SRCS} ${ZX_LIB_SRCS}
    COMMENT "Assembling apps/zx-vvv -> vvv.bin"
    VERBATIM)
# The link speed test (M9a) uses zx/lib/turbo.asm directly until the menu
# offers it (M9b).
add_custom_command(
    OUTPUT ${LINKTEST_BIN}
    COMMAND ${SJASMPLUS} --nologo --inc=${SDK_DIR} --inc=${ZX_DIR}/lib --inc=${LINKTEST_DIR}
            ${LINKTEST_DIR}/linktest.asm
    WORKING_DIRECTORY ${ZX_OUT}
    DEPENDS ${LINKTEST_DIR}/linktest.asm ${LINKTEST_DIR}/speeds.inc ${ZX_LIB_SRCS}
    COMMENT "Assembling apps/linktest -> linktest.bin"
    VERBATIM)
add_custom_command(
    OUTPUT ${ZXDB_BIN}
    COMMAND ${SJASMPLUS} --nologo --inc=${SDK_DIR} ${REPO_DIR}/apps/zxdb/zxdb.asm
    WORKING_DIRECTORY ${ZX_OUT}
    DEPENDS ${REPO_DIR}/apps/zxdb/zxdb.asm ${ZX_LIB_SRCS}
    COMMENT "Assembling apps/zxdb -> zxdb.bin"
    VERBATIM)
add_custom_command(
    OUTPUT ${SNAPSTUB_BIN}
    COMMAND ${SJASMPLUS} --nologo --inc=${ZX_DIR}/lib ${ZX_DIR}/snap/stub.asm
    WORKING_DIRECTORY ${ZX_OUT}
    DEPENDS ${ZX_DIR}/snap/stub.asm ${ZX_LIB_SRCS}
    COMMENT "Assembling zx/snap -> snapstub.bin"
    VERBATIM)
add_custom_target(zxprograms DEPENDS ${MENU_TAP} ${MENU_BIN} ${BOOT_TAP} ${WIFI_BIN} ${VVV_BIN} ${LINKTEST_BIN} ${ZXDB_BIN} ${SNAPSTUB_BIN})
target_add_binary_data(${COMPONENT_LIB} ${MENU_TAP} BINARY DEPENDS zxprograms)
target_add_binary_data(${COMPONENT_LIB} ${MENU_BIN} BINARY DEPENDS zxprograms)
target_add_binary_data(${COMPONENT_LIB} ${BOOT_TAP} BINARY DEPENDS zxprograms)
target_add_binary_data(${COMPONENT_LIB} ${WIFI_BIN} BINARY DEPENDS zxprograms)
target_add_binary_data(${COMPONENT_LIB} ${VVV_BIN} BINARY DEPENDS zxprograms)
target_add_binary_data(${COMPONENT_LIB} ${LINKTEST_BIN} BINARY DEPENDS zxprograms)
target_add_binary_data(${COMPONENT_LIB} ${ZXDB_BIN} BINARY DEPENDS zxprograms)
target_add_binary_data(${COMPONENT_LIB} ${SNAPSTUB_BIN} BINARY DEPENDS zxprograms)
