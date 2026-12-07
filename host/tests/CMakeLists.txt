add_executable(test_smoke test_smoke.c)
target_link_libraries(test_smoke PRIVATE tape)
add_test(NAME smoke COMMAND test_smoke)

add_executable(test_tape test_tape.c)
target_link_libraries(test_tape PRIVATE tape)
add_test(NAME tape COMMAND test_tape ${CMAKE_CURRENT_SOURCE_DIR}/data/zx48k-save-test.wav)

add_executable(test_translit test_translit.c)
target_link_libraries(test_translit PRIVATE translit)
add_test(NAME translit COMMAND test_translit)
