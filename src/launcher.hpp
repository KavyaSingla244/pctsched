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
};

struct RunResult {
    Outcome outcome = Outcome::Ok;
    int code = 0;  // signal number or exit code
};

RunResult run_target(const LaunchOptions &o, const std::function<void()> &on_tick);

}  // namespace pct
