cmake_minimum_required(VERSION 3.20)
project(pctsched LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(PCT_BUILD_BPF "Build the BPF scheduler and loaders (needs clang + libbpf)" ON)

# ---- Benchmarks: plain pthread programs, no BPF dependency ----
add_subdirectory(bench/own_bugs)
add_subdirectory(bench/sctbench)
add_subdirectory(bench/sctbench/real)

# ---- Trace inspection/export: no BPF or root needed ----
add_library(pct_trace STATIC src/trace_format.cpp)
# Symbolization and hang inspection (Phase 4); no BPF, testable without root.
add_library(pct_inspect STATIC src/symbolize.cpp src/inspect.cpp)
target_compile_options(pct_inspect PRIVATE -Wall -Wextra)
target_include_directories(pct_inspect PUBLIC src)
target_include_directories(pct_trace PUBLIC src)
add_executable(pcttrace src/pcttrace.cpp)
target_link_libraries(pcttrace PRIVATE pct_trace)
target_compile_options(pcttrace PRIVATE -Wall -Wextra)

# ---- Tests (no root): ctest --test-dir build ----
enable_testing()
add_executable(test_trace tests/test_trace.cpp)
target_link_libraries(test_trace PRIVATE pct_trace)
set(SYNTH ${CMAKE_BINARY_DIR}/synthetic.pcttrace)
add_test(NAME trace_roundtrip COMMAND test_trace ${SYNTH})

find_package(Threads REQUIRED)
add_executable(hang_targets tests/hang_targets.c)
target_compile_options(hang_targets PRIVATE -O0 -g -fno-omit-frame-pointer)
target_link_libraries(hang_targets PRIVATE Threads::Threads)
add_executable(starve_burst tests/starve_burst.c)
target_compile_options(starve_burst PRIVATE -O1 -g -fno-omit-frame-pointer)
target_link_libraries(starve_burst PRIVATE Threads::Threads)
add_executable(test_inspect tests/test_inspect.cpp)
target_compile_options(test_inspect PRIVATE -O0 -g -fno-omit-frame-pointer)
target_link_libraries(test_inspect PRIVATE pct_inspect)
add_test(NAME hang_inspection COMMAND test_inspect $<TARGET_FILE:hang_targets>)
add_executable(test_launcher tests/test_launcher.cpp src/launcher.cpp)
target_compile_options(test_launcher PRIVATE -O0 -g)
target_link_libraries(test_launcher PRIVATE pct_inspect pct_trace)
add_executable(test_symbolize tests/test_symbolize.cpp)
target_compile_options(test_symbolize PRIVATE -O0 -g)
target_link_libraries(test_symbolize PRIVATE pct_inspect Threads::Threads)
add_test(NAME symbolize_fallbacks COMMAND test_symbolize)
add_test(NAME launcher_capture COMMAND test_launcher $<TARGET_FILE:hang_targets>)
add_test(NAME pcttrace_info COMMAND pcttrace info ${SYNTH})
add_test(NAME pcttrace_schedule COMMAND pcttrace schedule ${SYNTH})
add_test(NAME pcttrace_perfetto COMMAND pcttrace perfetto ${SYNTH} ${CMAKE_BINARY_DIR}/synthetic.json)
add_test(NAME perfetto_json_valid
  COMMAND python3 ${CMAKE_SOURCE_DIR}/tests/check_perfetto.py ${CMAKE_BINARY_DIR}/synthetic.json)
set_tests_properties(pcttrace_info pcttrace_schedule pcttrace_perfetto
  PROPERTIES DEPENDS trace_roundtrip)
set_tests_properties(perfetto_json_valid PROPERTIES DEPENDS pcttrace_perfetto)

if(NOT PCT_BUILD_BPF)
  return()
endif()

# ---- BPF toolchain ----
find_program(CLANG clang REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBBPF REQUIRED IMPORTED_TARGET libbpf)

execute_process(COMMAND uname -m OUTPUT_VARIABLE ARCH OUTPUT_STRIP_TRAILING_WHITESPACE)
if(ARCH STREQUAL "x86_64")
  set(BPF_ARCH x86)
elseif(ARCH STREQUAL "aarch64")
  set(BPF_ARCH arm64)
else()
  set(BPF_ARCH ${ARCH})
endif()

# vmlinux.h is generated from the running kernel's BTF (not committed: it is
# kernel-specific and 3+ MB). Delete it to regenerate after a kernel upgrade.
set(VMLINUX_H ${CMAKE_SOURCE_DIR}/bpf/vmlinux.h)
if(NOT EXISTS ${VMLINUX_H})
  find_program(BPFTOOL bpftool PATHS /usr/sbin /usr/local/sbin REQUIRED)
  message(STATUS "Generating bpf/vmlinux.h from /sys/kernel/btf/vmlinux")
  execute_process(
    COMMAND ${BPFTOOL} btf dump file /sys/kernel/btf/vmlinux format c
    OUTPUT_FILE ${VMLINUX_H}
    RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    file(REMOVE ${VMLINUX_H})
    message(FATAL_ERROR "bpftool btf dump failed")
  endif()
endif()

# bpf_object(<name>) compiles bpf/<name>.bpf.c into ${CMAKE_BINARY_DIR}/<name>.bpf.o
function(bpf_object name)
  set(src ${CMAKE_SOURCE_DIR}/bpf/${name}.bpf.c)
  set(out ${CMAKE_BINARY_DIR}/${name}.bpf.o)
  file(GLOB bpf_headers ${CMAKE_SOURCE_DIR}/bpf/*.h)
  add_custom_command(
    OUTPUT ${out}
    # -fms-extensions: kernel 7.0 headers embed anonymous tagged structs
    # (e.g. "struct aes_enckey;" as a member); without it clang drops them.
    COMMAND ${CLANG} -g -O2 -Wall -fms-extensions -Wno-microsoft-anon-tag
            -target bpf -D__TARGET_ARCH_${BPF_ARCH}
            -I${CMAKE_SOURCE_DIR}/bpf ${LIBBPF_CFLAGS}
            -c ${src} -o ${out}
    DEPENDS ${src} ${bpf_headers}
    COMMENT "BPF ${name}.bpf.c"
    VERBATIM)
  add_custom_target(${name}_bpf ALL DEPENDS ${out})
endfunction()

# ---- Phase 0 smoke test ----
bpf_object(smoke)
add_executable(pct_smoke src/smoke_main.cpp)
add_dependencies(pct_smoke smoke_bpf)
target_link_libraries(pct_smoke PRIVATE PkgConfig::LIBBPF)
target_compile_definitions(pct_smoke PRIVATE
  SMOKE_BPF_OBJ="${CMAKE_BINARY_DIR}/smoke.bpf.o")
target_compile_options(pct_smoke PRIVATE -Wall -Wextra)

# ---- Phase 1+: pctsched ----
bpf_object(pct)
add_executable(pctsched src/pctsched.cpp src/scheduler.cpp src/launcher.cpp)
add_dependencies(pctsched pct_bpf)
target_link_libraries(pctsched PRIVATE PkgConfig::LIBBPF pct_trace pct_inspect)
target_compile_definitions(pctsched PRIVATE
  PCT_BPF_OBJ="${CMAKE_BINARY_DIR}/pct.bpf.o")
target_compile_options(pctsched PRIVATE -Wall -Wextra)

# ---- PMU feasibility spike (option C) ----
foreach(probe count kick timer irqwork)
  bpf_object(spike_${probe})
endforeach()
add_executable(pmu_spike src/spike/pmu_spike.cpp)
add_dependencies(pmu_spike spike_count_bpf spike_kick_bpf spike_timer_bpf spike_irqwork_bpf)
target_link_libraries(pmu_spike PRIVATE PkgConfig::LIBBPF ${CMAKE_DL_LIBS})
target_compile_definitions(pmu_spike PRIVATE SPIKE_OBJ_DIR="${CMAKE_BINARY_DIR}")
target_compile_options(pmu_spike PRIVATE -Wall -Wextra -O1)
target_link_options(pmu_spike PRIVATE -rdynamic)  # so dladdr can name sampled IPs
