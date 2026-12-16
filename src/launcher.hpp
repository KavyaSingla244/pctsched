// Fork + exec the target pinned to one CPU under SCHED_EXT, wait for it with
// a hang timeout, calling `on_tick` every few milliseconds (to drain the ring
// buffer while the target runs).
#pragma once

#include <sys/types.h>

#include <functional>
#include <vector>

#include "trace_format.hpp"

namespace pct {

struct LaunchOptions {
    char **argv = nullptr;
    int cpu = 0;               // target CPU (when `cpus` is empty)
    std::vector<int> cpus;     // target CPU set (Phase 6)
    double timeout_s = 5.0;
    bool keep_aslr = false;
    int tick_ms = 5;
    bool allow_core = false;     // default: core limit 1 byte, so crashes end fast
    double core_grace_s = 10.0;  // extra wait if the timeout hits mid core dump
    // End the run as a hang once every target thread has been in an untimed
    // futex wait for this long (nothing inside the process can wake them).
    // 0 = only the timeout ends a hang.
    double quiesce_s = 0.05;
    // Trace the target with ptrace so that a fatal signal stops it instead
    // of killing it: `on_capture` then runs on the frozen process (to write a
    // core file). Thread creation costs an extra ptrace stop, so capture mode
    // perturbs timing slightly; use it for replays, not for exploration.
    bool capture = false;
    bool sched_ext = true;  // false: leave the default scheduler (launcher tests)
};

// Capture mode: the thread that received the fatal signal, as it stood.
struct CrashPoint {
    pid_t tid = 0;
    int sig = 0;
    uint64_t ip = 0, sp = 0, bp = 0;
    uint64_t fault_addr = 0;
};

struct RunResult {
    Outcome outcome = Outcome::Ok;
    int code = 0;           // signal number or exit code
    bool quiesced = false;  // hang declared early: every thread stuck in a futex wait
    bool captured = false;  // capture mode: on_capture ran on the stopped process
};

struct LaunchHooks {
    std::function<void()> on_tick;
    // After fork, before the child execs: false aborts the run (SetupFailed).
    std::function<bool(pid_t)> on_spawn;
    // A hung target, still alive and untraced, before it is killed.
    std::function<void(pid_t)> on_hang;
    // Capture mode: a crashed target, stopped (SIGSTOP) at its fatal signal.
    std::function<void(pid_t, const CrashPoint &)> on_capture;
};

RunResult run_target(const LaunchOptions &o, const LaunchHooks &hooks);

}  // namespace pct
