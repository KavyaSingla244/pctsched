# Known-bug corpus. Built -O0 -g so each racy load/store stays a separate
# instruction and GDB shows real line numbers during replay.
set(BUG_PROGRAMS
  lost_update toctou abba_deadlock lost_wakeup order_violation double_free spin_wait
  contended_mutex window_race)

find_package(Threads REQUIRED)
foreach(prog ${BUG_PROGRAMS})
  add_executable(${prog} ${prog}.c)
  # -UNDEBUG: the default RelWithDebInfo build defines NDEBUG, which would
  # silently remove any assert() a bug program uses as its failure oracle.
  target_compile_options(${prog} PRIVATE -O0 -g -Wall -UNDEBUG)
  target_link_libraries(${prog} PRIVATE Threads::Threads)
  set_target_properties(${prog} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bench)
endforeach()
