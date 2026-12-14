add_executable(test_smoke test_smoke.c)
target_link_libraries(test_smoke PRIVATE tape)
add_test(NAME smoke COMMAND test_smoke)

add_executable(test_tape test_tape.c)
target_link_libraries(test_tape PRIVATE tape)
add_test(NAME tape COMMAND test_tape ${CMAKE_CURRENT_SOURCE_DIR}/data/zx48k-save-test.wav)

add_executable(test_translit test_translit.c)
target_link_libraries(test_translit PRIVATE translit)
add_test(NAME translit COMMAND test_translit)

# The zxdb service's JSON walker and records (components/zxdb): edge cases
# here; host/tools/zxdbtest.py checks real API replies through zxdbdump.
add_executable(test_zxdb test_zxdb.c)
target_link_libraries(test_zxdb PRIVATE zxdb)
add_test(NAME zxdb COMMAND test_zxdb)
