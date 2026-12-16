# SCTBench "concurrent-software-benchmarks" (CS) set, unmodified sources from
# https://github.com/mc-imperial/sctbench (MIT, see LICENSE.txt).
# Built like SCTBench's own build.py (gcc -O0 -g -pthread), plus -UNDEBUG so the
# assert() oracles survive the RelWithDebInfo build, and -w: the sources are
# 2008-era C with implicit declarations and void main().
file(GLOB SCT_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/cs/*.c)
find_package(Threads REQUIRED)
foreach(src ${SCT_SOURCES})
  get_filename_component(name ${src} NAME_WE)
  add_executable(sct_${name} ${src})
  target_compile_options(sct_${name} PRIVATE -O0 -g -w -UNDEBUG)
  target_link_libraries(sct_${name} PRIVATE Threads::Threads)
  set_target_properties(sct_${name} PROPERTIES OUTPUT_NAME ${name}
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bench/sctbench)
endforeach()
