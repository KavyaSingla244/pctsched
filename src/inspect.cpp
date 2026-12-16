#include "inspect.hpp"

#include <dirent.h>
#include <linux/futex.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace pct {

namespace {

constexpr long kFutexNr = SYS_futex;  // 202 on x86_64
constexpr int kMaxFrames = 24;

std::vector<pid_t> list_threads(pid_t pid) {
    std::vector<pid_t> out;
    std::string dir = "/proc/" + std::to_string(pid) + "/task";
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d))
            if (e->d_name[0] >= '0' && e->d_name[0] <= '9') out.push_back(atoi(e->d_name));
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string read_file(const std::string &path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// /proc/<pid>/task/<tid>/syscall: "nr arg0 ... arg5 sp pc", or "running".
bool read_syscall(pid_t pid, pid_t tid, long &nr, uint64_t args[6]) {
    std::string s = read_file("/proc/" + std::to_string(pid) + "/task/" + std::to_string(tid) +
                              "/syscall");
    nr = -1;
    if (s.empty() || s.rfind("running", 0) == 0) return false;
    unsigned long long a[6] = {};
    long n = -1;
    if (sscanf(s.c_str(), "%ld %llx %llx %llx %llx %llx %llx", &n, &a[0], &a[1], &a[2], &a[3],
               &a[4], &a[5]) < 1)
        return false;
    nr = n;
    for (int i = 0; i < 6; i++) args[i] = a[i];
    return true;
}

// An indefinite futex wait: FUTEX_WAIT / WAIT_BITSET with a NULL timeout,
// or a PI lock without one.
bool untimed_futex_wait(long nr, const uint64_t args[6]) {
    if (nr != kFutexNr) return false;
    int op = static_cast<int>(args[1]) & FUTEX_CMD_MASK;
    bool waits = op == FUTEX_WAIT || op == FUTEX_WAIT_BITSET || op == FUTEX_LOCK_PI ||
                 op == FUTEX_LOCK_PI2 || op == FUTEX_WAIT_REQUEUE_PI;
    return waits && args[3] == 0;
}

bool stat_of(pid_t pid, pid_t tid, char &state, uint64_t &ticks) {
    std::string s = read_file("/proc/" + std::to_string(pid) + "/task/" + std::to_string(tid) +
                              "/stat");
    size_t rp = s.rfind(')');  // comm may contain spaces and parentheses
    if (rp == std::string::npos || rp + 2 >= s.size()) return false;
    std::istringstream in(s.substr(rp + 2));
    std::string f;
    std::vector<std::string> fields;
    while (in >> f) fields.push_back(f);
    if (fields.size() < 13) return false;
    state = fields[0][0];
    ticks = std::stoull(fields[11]) + std::stoull(fields[12]);  // utime, stime
    return true;
}

bool read_mem(pid_t pid, uint64_t addr, void *buf, size_t len) {
    iovec local{buf, len}, remote{reinterpret_cast<void *>(addr), len};
    return process_vm_readv(pid, &local, 1, &remote, 1, 0) == static_cast<ssize_t>(len);
}

// Frame-pointer walk from a thread's registers, reading the target's memory.
std::vector<uint64_t> walk_frames(pid_t pid, uint64_t ip, uint64_t sp, uint64_t bp) {
    std::vector<uint64_t> pcs{ip};
    // A thread stopped in a small libc wrapper (a blocked syscall) may have no
    // frame of its own: its caller's return address is then at the top of the
    // stack. Take it when it differs from the frame chain's first entry;
    // non-code values are dropped later by the caller.
    uint64_t top = 0, fp = bp, first_ret = 0, tmp[2];
    if (fp && read_mem(pid, fp, tmp, sizeof(tmp))) first_ret = tmp[1];
    if (read_mem(pid, sp, &top, sizeof(top)) && top != first_ret) pcs.push_back(top);
    for (int i = 0; fp && i < kMaxFrames; i++) {
        uint64_t fr[2];  // saved rbp, return address
        if (!read_mem(pid, fp, fr, sizeof(fr)) || !fr[1]) break;
        pcs.push_back(fr[1]);
        if (fr[0] <= fp) break;  // stacks grow down: frames must move up
        fp = fr[0];
    }
    return pcs;
}

// Stop one thread with PTRACE_SEIZE + PTRACE_INTERRUPT, read its registers,
// walk its stack, detach (the thread resumes; an interrupted futex wait
// restarts).
std::vector<uint64_t> user_stack(pid_t pid, pid_t tid) {
    std::vector<uint64_t> pcs;
    if (ptrace(PTRACE_SEIZE, tid, nullptr, nullptr)) return pcs;
    if (ptrace(PTRACE_INTERRUPT, tid, nullptr, nullptr) == 0) {
        int status = 0;
        if (waitpid(tid, &status, __WALL) == tid) {
            user_regs_struct regs{};
            if (ptrace(PTRACE_GETREGS, tid, nullptr, &regs) == 0)
                pcs = walk_frames(pid, regs.rip, regs.rsp, regs.rbp);
        }
    }
    ptrace(PTRACE_DETACH, tid, nullptr, nullptr);
    return pcs;
}

std::vector<Frame> symbolize_pcs(const std::vector<uint64_t> &pcs, const ProcessMaps &maps,
                                 Symbolizer &sym) {
    std::vector<Frame> out;
    for (size_t i = 0; i < pcs.size(); i++) {
        std::string path;
        uint64_t off = 0;
        // Anything outside an executable file mapping is not a code address
        // (a stale stack word, or JIT code): drop it.
        if (!maps.locate(pcs[i], path, off)) continue;
        out.push_back(sym.from_file_offset(path, off, i > 0));
    }
    return out;
}

std::string basename_of(const std::string &p) {
    size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

}  // namespace

std::vector<Frame> stack_from_regs(pid_t pid, uint64_t ip, uint64_t sp, uint64_t bp,
                                   Symbolizer &sym) {
    ProcessMaps maps;
    maps.load(pid);
    return symbolize_pcs(walk_frames(pid, ip, sp, bp), maps, sym);
}

const char *hang_kind_name(HangKind k) {
    switch (k) {
    case HangKind::Deadlock: return "deadlock";
    case HangKind::AllBlocked: return "all-blocked";
    case HangKind::Spinning: return "spinning";
    case HangKind::Slow: return "slow";
    default: return "unknown";
    }
}

bool all_threads_waiting(pid_t pid) {
    std::vector<pid_t> tids = list_threads(pid);
    if (tids.empty()) return false;
    for (pid_t tid : tids) {
        long nr;
        uint64_t args[6];
        if (!read_syscall(pid, tid, nr, args) || !untimed_futex_wait(nr, args)) return false;
    }
    return true;
}

HangReport inspect_hang(pid_t pid, Symbolizer &sym, const std::string &exe) {
    HangReport rep;
    ProcessMaps maps;
    maps.load(pid);
    std::string exe_base = basename_of(exe);
    std::vector<pid_t> tids = list_threads(pid);
    std::set<pid_t> tidset(tids.begin(), tids.end());

    for (pid_t tid : tids) {
        ThreadReport t;
        t.tid = tid;
        stat_of(pid, tid, t.state, t.cpu_ticks);
        uint64_t args[6] = {};
        read_syscall(pid, tid, t.syscall, args);
        if (untimed_futex_wait(t.syscall, args)) {
            t.waiting = true;
            t.futex = args[0];
            t.futex_name = sym.data_symbol(maps, t.futex);
            // glibc's pthread_mutex_t starts with {int __lock; unsigned
            // __count; int __owner;}: a waiter has set __lock to 2. A joiner
            // waits on the joined thread's tid word, which holds its tid.
            int32_t word[3] = {};
            if (read_mem(pid, t.futex, word, sizeof(word))) {
                if (word[0] != 0 && tidset.count(word[0]) && word[0] != tid) {
                    t.wait_kind = ThreadReport::WaitKind::Join;
                    t.waits_for = word[0];
                } else if ((word[0] == 1 || word[0] == 2) && tidset.count(word[2])) {
                    t.wait_kind = ThreadReport::WaitKind::Mutex;
                    t.waits_for = word[2];
                } else {
                    t.wait_kind = ThreadReport::WaitKind::Other;
                }
            }
        }
        rep.threads.push_back(std::move(t));
    }

    // Stacks, while every thread is still where it got stuck.
    for (ThreadReport &t : rep.threads) {
        t.stack = symbolize_pcs(user_stack(pid, t.tid), maps, sym);
        for (const Frame &f : t.stack) {
            if (f.file == exe_base && f.function != "?") {
                t.user_function = f.function;
                break;
            }
        }
    }

    // Sample CPU time again: a thread that keeps running is spinning.
    usleep(20000);
    bool any_spinning = false, all_waiting = !rep.threads.empty();
    for (ThreadReport &t : rep.threads) {
        char st;
        uint64_t ticks = 0;
        if (stat_of(pid, t.tid, st, ticks) && (ticks > t.cpu_ticks || st == 'R')) any_spinning = true;
        if (!t.waiting) all_waiting = false;
    }

    // Deadlock: a cycle in the wait-for graph (mutex owner / join target).
    std::map<pid_t, pid_t> edge;
    for (const ThreadReport &t : rep.threads)
        if (t.waits_for) edge[t.tid] = t.waits_for;
    for (const ThreadReport &t : rep.threads) {
        std::vector<pid_t> path;
        pid_t cur = t.tid;
        while (edge.count(cur) && std::find(path.begin(), path.end(), cur) == path.end()) {
            path.push_back(cur);
            cur = edge[cur];
        }
        auto it = std::find(path.begin(), path.end(), cur);
        if (it != path.end()) {
            rep.cycle.assign(it, path.end());
            break;
        }
    }

    if (!rep.cycle.empty())
        rep.kind = HangKind::Deadlock;
    else if (any_spinning)
        rep.kind = HangKind::Spinning;
    else if (all_waiting)
        rep.kind = HangKind::AllBlocked;
    else
        rep.kind = HangKind::Slow;  // blocked, but in something that can time out or be woken
    return rep;
}

std::string HangReport::signature() const {
    // Kind plus, per relevant thread, "function@lock": stable across runs
    // (no tids or addresses). Relevant = the cycle for deadlocks, else all.
    std::vector<std::string> parts;
    for (const ThreadReport &t : threads) {
        if (!cycle.empty() && std::find(cycle.begin(), cycle.end(), t.tid) == cycle.end()) continue;
        std::string p = t.user_function.empty() ? "?" : t.user_function;
        if (t.waiting) {
            // Variable name without the offset inside it (glibc-internal layout).
            std::string var = t.futex_name.substr(0, t.futex_name.find('+'));
            p += t.wait_kind == ThreadReport::WaitKind::Join ? "@join"
                 : "@" + (var.empty() ? std::string("futex") : var);
        } else {
            p += t.state == 'R' ? "@running" : "@blocked";
        }
        parts.push_back(p);
    }
    std::sort(parts.begin(), parts.end());
    std::string s = hang_kind_name(kind);
    for (const std::string &p : parts) s += " " + p;
    return s;
}

std::string HangReport::describe() const {
    std::ostringstream o;
    o << "hang: " << hang_kind_name(kind);
    if (!cycle.empty()) {
        o << " (cycle:";
        for (pid_t t : cycle) o << " " << t;
        o << ")";
    }
    o << "\n";
    for (const ThreadReport &t : threads) {
        o << "  thread " << t.tid << " [" << t.state << "] ";
        if (t.waiting) {
            o << "waits on futex 0x" << std::hex << t.futex << std::dec;
            if (!t.futex_name.empty()) o << " (" << t.futex_name << ")";
            if (t.wait_kind == ThreadReport::WaitKind::Mutex)
                o << ": mutex held by " << t.waits_for;
            else if (t.wait_kind == ThreadReport::WaitKind::Join)
                o << ": joining thread " << t.waits_for;
            else
                o << ": no owner (condition variable, semaphore, ...)";
        } else if (t.syscall >= 0) {
            o << "in syscall " << t.syscall;
        } else {
            o << "running";
        }
        o << "\n";
        for (size_t i = 0; i < t.stack.size() && i < 8; i++) o << "      " << t.stack[i].str() << "\n";
    }
    return o.str();
}

}  // namespace pct
