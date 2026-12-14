# Host tools and tests, built against the shared tape library.
add_executable(tap2wav tap2wav.c)
target_link_libraries(tap2wav PRIVATE tape)

add_executable(wav2tap wav2tap.c)
target_link_libraries(wav2tap PRIVATE tape)

# zxfuzz: runs zx-vvv's own code in an emulated 48K, for fuzzing (M6).
add_executable(zxfuzz ${CMAKE_SOURCE_DIR}/apps/zx-vvv/host/fuzz/zxfuzz.c)
target_include_directories(zxfuzz PRIVATE ${CMAKE_SOURCE_DIR}/host/third_party/chips)
target_compile_options(zxfuzz PRIVATE -O2)

# turbotest: the turbo loader (zx/lib/turbo.asm) in an emulated Z80 (M9a).
add_executable(turbotest turbo/turbotest.c)
target_include_directories(turbotest PRIVATE ${CMAKE_SOURCE_DIR}/host/third_party/chips)
target_link_libraries(turbotest PRIVATE tape zxdb snap)
target_compile_options(turbotest PRIVATE -O2)

# zxdbdump: the zxdb service's records from a saved API reply, as text
# (host/tools/zxdbtest.py compares them with the JSON).
add_executable(zxdbdump zxdbdump.c)
target_link_libraries(zxdbdump PRIVATE zxdb)

add_subdirectory(tests)
