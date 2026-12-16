// Fork + exec the target pinned to one CPU under SCHED_EXT, wait for it with
// a hang timeout, calling `on_tick` every few milliseconds (to drain the ring
// buffer while the target runs).
#pragma once

#include <functional>

#include "trace_format.hpp"

namespace pct {

struct LaunchOptions {
    char **argv = nullptr;
    int cpu = 0;
    double timeout_s = 5.0;
    bool keep_aslr = false;
    int tick_ms = 5;
    bool allow_core = false;     // default: RLIMIT_CORE=0 so crashes end fast
    double core_grace_s = 10.0;  // extra wait if the timeout hits mid core dump
    // End the run as a hang once every target thread has been in an untimed
    // futex wait for this long (nothing inside the process can wake them).
    // 0 = only the timeout ends a hang.
    double quiesce_s = 0.05;
};

struct RunResult {
    Outcome outcome = Outcome::Ok;
    int code = 0;          // signal number or exit code
    bool quiesced = false; // hang declared early: every thread stuck in a futex wait
};

// `on_hang` runs while a hung target is still alive (before it is killed),
// for inspection.
RunResult run_target(const LaunchOptions &o, const std::function<void()> &on_tick,
                     const std::function<void(pid_t)> &on_hang = {});

}  // namespace pct
