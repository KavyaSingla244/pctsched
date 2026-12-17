# Real-application concurrency bugs collected by SCTBench
# (https://github.com/mc-imperial/sctbench, MIT; each program keeps its own
# licence: aget and pbzip2/bzip2 in their source folders). Unmodified sources,
# built with each program's original flags plus -UNDEBUG (keep assert oracles)
# and -w (old code). Binaries go to build/bench/real/.
find_package(Threads REQUIRED)
set(R ${CMAKE_CURRENT_SOURCE_DIR})
set(OUT ${CMAKE_BINARY_DIR}/bench/real)

# aget (EnderUNIX download accelerator), bug 2: save_log races http_get.
file(GLOB AGET_SRC ${R}/conc-bugs/aget-bug2/aget-devel/*.c)
add_executable(real_aget ${AGET_SRC})
# Aget.c:137 passes snprintf a size 2 bytes larger than its buffer (harmless:
# the string is short), which glibc FORTIFY_SOURCE aborts on before any thread
# starts; turn the check off rather than edit the source.
target_compile_options(real_aget PRIVATE -g -w -UNDEBUG -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0)

# pbzip2 0.9.4 with bzip2 1.0.6: main frees the queue while consumers run.
set(BZ ${R}/conc-bugs/pbzip2-0.9.4/bzip2-1.0.6)
add_library(real_bz2 STATIC ${BZ}/blocksort.c ${BZ}/huffman.c ${BZ}/crctable.c
  ${BZ}/randtable.c ${BZ}/compress.c ${BZ}/decompress.c ${BZ}/bzlib.c)
target_compile_options(real_bz2 PRIVATE -O2 -g -w -D_FILE_OFFSET_BITS=64)
add_executable(real_pbzip2 ${R}/conc-bugs/pbzip2-0.9.4/pbzip2-0.9.4/pbzip2.cpp)
target_include_directories(real_pbzip2 PRIVATE ${BZ})
target_compile_options(real_pbzip2 PRIVATE -O0 -g -w -UNDEBUG -D_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64)
target_link_libraries(real_pbzip2 PRIVATE real_bz2)

# java.lang.StringBuffer (JDK 1.4) append atomicity violation, C++ port.
add_executable(real_stringbuffer ${R}/conc-bugs/stringbuffer-jdk1.4/main.cpp
  ${R}/conc-bugs/stringbuffer-jdk1.4/stringbuffer.cpp)
target_compile_options(real_stringbuffer PRIVATE -g -w -UNDEBUG)

# SafeStack: lock-free stack (ABA-style bug).
add_executable(real_safestack ${R}/safestack/SafeStack.cpp)
target_compile_options(real_safestack PRIVATE -std=c++11 -g -O0 -w -UNDEBUG)

# Inspect benchmarks: qsort_mt (multithreaded quicksort, has a bug) and
# bzip2smp (SMP bzip2, bug-free: overhead / false-positive check).
add_executable(real_qsort_mt ${R}/inspect_benchmarks/qsort_mt.c)
target_compile_options(real_qsort_mt PRIVATE -g -w -UNDEBUG)
add_executable(real_bzip2smp ${R}/inspect_benchmarks/bzip2smp.comb.c)
target_compile_options(real_bzip2smp PRIVATE -g -w -UNDEBUG)

foreach(t real_aget real_pbzip2 real_stringbuffer real_safestack real_qsort_mt real_bzip2smp)
  target_link_libraries(${t} PRIVATE Threads::Threads)
  string(REPLACE "real_" "" name ${t})
  set_target_properties(${t} PROPERTIES OUTPUT_NAME ${name} RUNTIME_OUTPUT_DIRECTORY ${OUT})
endforeach()
