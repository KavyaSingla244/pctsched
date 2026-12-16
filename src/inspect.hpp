// Look inside a running (stuck) target process: which system call each thread
// is blocked in, its user stack, and who it is waiting for. Used to classify
// hangs before the process is killed, and to end a run early once every
// thread is waiting with no way to be woken.
//
// Needs ptrace access to the target (its parent, or root).
#pragma once

#include <sys/types.h>

#include <string>
#include <vector>

#include "symbolize.hpp"

namespace pct {

struct ThreadReport {
    pid_t tid = 0;
    char state = '?';              // from /proc/<tid>/stat: R, S, D, T, ...
    long syscall = -1;             // -1 running/unknown
    bool waiting = false;          // blocked in a futex wait with no timeout
    uint64_t futex = 0;            // futex word address when waiting
    std::string futex_name;        // global variable it belongs to, if any
    enum class WaitKind { None, Mutex, Join, Other } wait_kind = WaitKind::None;
    pid_t waits_for = 0;           // mutex owner / thread being joined
    uint64_t cpu_ticks = 0;        // utime + stime
    std::vector<Frame> stack;      // innermost first
    std::string user_function;     // first frame in the target executable itself
};

enum class HangKind { Unknown, Deadlock, AllBlocked, Spinning, Slow };
const char *hang_kind_name(HangKind k);

struct HangReport {
    HangKind kind = HangKind::Unknown;
    std::vector<ThreadReport> threads;
    std::vector<pid_t> cycle;       // deadlock: tids in wait-for order
    std::string signature() const;  // stable across runs: kind + functions + lock names
    std::string describe() const;   // multi-line, for humans
};

// Cheap check (reads /proc only): is every thread of `pid` in an untimed
// futex wait? Such a process can only be woken from outside, so for a
// self-contained test program it is stuck for good.
bool all_threads_waiting(pid_t pid);

// Full inspection: stacks (ptrace), wait-for graph (reads the target's
// memory), and a verdict. `exe` is the target executable's path, used to
// pick each thread's "user function". The process is left running.
HangReport inspect_hang(pid_t pid, Symbolizer &sym, const std::string &exe);

// Symbolized stack of a stopped thread whose registers are already known
// (capture mode reads them while the thread sits at its fatal signal).
std::vector<Frame> stack_from_regs(pid_t pid, uint64_t ip, uint64_t sp, uint64_t bp,
                                   Symbolizer &sym);

}  // namespace pct
