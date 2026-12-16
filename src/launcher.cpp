#include "launcher.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/personality.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/user.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <optional>
#include <set>
#include <string>

#include "inspect.hpp"

#ifndef SCHED_EXT
#define SCHED_EXT 7
#endif

namespace pct {

namespace {

using clock_t_ = std::chrono::steady_clock;

// glibc's <sys/pidfd.h> lacks extern "C" guards, so call the syscall directly.
int pidfd_open_(pid_t pid) { return static_cast<int>(syscall(SYS_pidfd_open, pid, 0)); }

// Child side: wait for the parent's go-ahead (it attaches counters or ptrace
// first), then pin, disable ASLR, switch to SCHED_EXT, exec. Setup errors are
// reported through `errfd` (close-on-exec, so a successful exec sends nothing).
[[noreturn]] void child_exec(const LaunchOptions &o, int gofd, int errfd) {
    auto fail = [&](const char *what) {
        int e = errno;
        dprintf(errfd, "%s: %s", what, strerror(e));
        _exit(127);
    };
    setpgid(0, 0);  // own process group, so a hang can be killed as a unit
    char c;
    if (read(gofd, &c, 1) != 1) _exit(127);  // parent gave up
    close(gofd);
    cpu_set_t set;
    CPU_ZERO(&set);
    if (o.cpus.empty()) CPU_SET(o.cpu, &set);
    for (int c : o.cpus) CPU_SET(c, &set);
    if (sched_setaffinity(0, sizeof(set), &set)) fail("sched_setaffinity");
    if (!o.keep_aslr && personality(ADDR_NO_RANDOMIZE) == -1) fail("personality");
    if (!o.allow_core) {
        // A limit of exactly 1 byte is the kernel's opt-out for piped
        // core_patterns (Ubuntu's apport): do_coredump() then skips the helper
        // entirely. With limit 0 the helper still starts, which costs
        // 50ms-1s per crash. For a file core_pattern 1 byte means no core.
        rlimit rl{1, 1};
        if (setrlimit(RLIMIT_CORE, &rl)) fail("setrlimit(RLIMIT_CORE)");
    }
    sched_param sp{};
    if (o.sched_ext && sched_setscheduler(0, SCHED_EXT, &sp)) fail("sched_setscheduler(SCHED_EXT)");
    execvp(o.argv[0], o.argv);
    fail("exec");
    __builtin_unreachable();
}

// True while the kernel is writing the process's core dump: it has already
// crashed, it is just not dead yet.
bool core_dumping(pid_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/status");
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("CoreDumping:", 0) == 0) return line.find('1') != std::string::npos;
    return false;
}

bool is_fatal_default(int sig) {
    return sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE || sig == SIGABRT ||
           sig == SIGSYS;
}

clock_t_::duration seconds(double s) {
    return std::chrono::duration_cast<clock_t_::duration>(std::chrono::duration<double>(s));
}

// Deadline + early-hang bookkeeping shared by both wait loops.
struct HangClock {
    const LaunchOptions &o;
    pid_t pid;
    clock_t_::time_point deadline;
    std::optional<clock_t_::time_point> stuck_since;
    bool extended = false, quiesced = false;

    HangClock(const LaunchOptions &opt, pid_t p)
        : o(opt), pid(p), deadline(clock_t_::now() + seconds(opt.timeout_s)) {}

    // True once the run should be declared hung.
    bool check() {
        // Early hang: all threads in untimed futex waits, continuously. One
        // sample could race with a wakeup in flight, so it must persist.
        if (o.quiesce_s > 0) {
            if (all_threads_waiting(pid)) {
                if (!stuck_since) stuck_since = clock_t_::now();
                if (clock_t_::now() - *stuck_since >= seconds(o.quiesce_s)) {
                    quiesced = true;
                    return true;
                }
            } else {
                stuck_since.reset();
            }
        }
        if (clock_t_::now() >= deadline) {
            // A crash whose core dump is still being written is not a hang.
            if (core_dumping(pid) && !extended) {
                deadline = clock_t_::now() + seconds(o.core_grace_s);
                extended = true;
                return false;
            }
            return true;
        }
        return false;
    }
};

// ---- capture mode: the target is a ptrace tracee ----

class Tracer {
public:
    explicit Tracer(pid_t pid) : pid_(pid) {}

    bool seize() {
        long opts = PTRACE_O_TRACECLONE | PTRACE_O_EXITKILL;
        if (ptrace(PTRACE_SEIZE, pid_, nullptr, reinterpret_cast<void *>(opts))) return false;
        threads_.insert(pid_);
        return true;
    }

    // Handle every pending stop. Returns true when the run is over: the
    // process exited (`status` set) or a thread stopped at a fatal signal
    // (`fatal_sig` set, process frozen by SIGSTOP and no longer traced).
    bool pump(int &status, int &fatal_sig, CrashPoint &cp) {
        for (;;) {
            int st = 0;
            pid_t t = waitpid(-1, &st, WNOHANG | __WALL);
            if (t <= 0) return false;
            if (WIFEXITED(st) || WIFSIGNALED(st)) {
                threads_.erase(t);
                if (t == pid_) {
                    status = st;
                    exited_ = true;
                    return true;
                }
                continue;
            }
            if (!WIFSTOPPED(st)) continue;
            int sig = WSTOPSIG(st);
            int event = st >> 16;
            if (event == PTRACE_EVENT_CLONE) {
                unsigned long child = 0;
                ptrace(PTRACE_GETEVENTMSG, t, nullptr, &child);
                threads_.insert(static_cast<pid_t>(child));
                ptrace(PTRACE_CONT, t, nullptr, nullptr);
            } else if (event == PTRACE_EVENT_STOP) {
                threads_.insert(t);  // a new thread's first stop, or a group-stop
                ptrace(PTRACE_CONT, t, nullptr, nullptr);
            } else if (event != 0) {
                ptrace(PTRACE_CONT, t, nullptr, nullptr);
            } else if (is_fatal_default(sig)) {
                user_regs_struct regs{};
                siginfo_t si{};
                ptrace(PTRACE_GETREGS, t, nullptr, &regs);
                ptrace(PTRACE_GETSIGINFO, t, nullptr, &si);
                cp = {t, sig, regs.rip, regs.rsp, regs.rbp,
                      reinterpret_cast<uint64_t>(si.si_addr)};
                freeze(t);
                fatal_sig = sig;
                return true;
            } else {
                // Any other signal: deliver it as the program would see it.
                ptrace(PTRACE_CONT, t, nullptr, reinterpret_cast<void *>(static_cast<long>(sig)));
            }
        }
    }

    // Stop tracing, leaving the process running (for hang inspection, which
    // needs its own ptrace access).
    void release() { detach_all(0, 0); }

private:
    // `crashed` sits in signal-delivery-stop: stop every other thread, then
    // detach them all with SIGSTOP instead of the fatal signal, so the whole
    // process ends up stopped where it failed.
    void freeze(pid_t crashed) { detach_all(crashed, SIGSTOP); }

    void detach_all(pid_t already_stopped, int sig) {
        for (pid_t t : threads_) {
            if (t == already_stopped) continue;
            if (ptrace(PTRACE_INTERRUPT, t, nullptr, nullptr)) continue;
            int st = 0;
            while (waitpid(t, &st, __WALL) < 0 && errno == EINTR) {
            }
        }
        for (pid_t t : threads_)
            ptrace(PTRACE_DETACH, t, nullptr, reinterpret_cast<void *>(static_cast<long>(sig)));
        threads_.clear();
    }

    pid_t pid_;
    std::set<pid_t> threads_;
    bool exited_ = false;
};

// Wait (up to ~1 s) until every thread of a SIGSTOPped process reports 'T'.
void wait_stopped(pid_t pid) {
    for (int i = 0; i < 200; i++) {
        std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
        std::string s((std::istreambuf_iterator<char>(f)), {});
        size_t rp = s.rfind(')');
        if (rp != std::string::npos && rp + 2 < s.size() && s[rp + 2] == 't') return;
        if (rp != std::string::npos && rp + 2 < s.size() && s[rp + 2] == 'T') return;
        usleep(5000);
    }
}

}  // namespace

RunResult run_target(const LaunchOptions &o, const LaunchHooks &h) {
    auto tick = [&] {
        if (h.on_tick) h.on_tick();
    };
    int errpipe[2], gopipe[2];
    if (pipe2(errpipe, O_CLOEXEC) || pipe2(gopipe, O_CLOEXEC)) {
        perror("pipe2");
        return {Outcome::SetupFailed, errno};
    }
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return {Outcome::SetupFailed, errno};
    }
    if (pid == 0) {
        close(errpipe[0]);
        close(gopipe[1]);
        child_exec(o, gopipe[0], errpipe[1]);
    }
    close(errpipe[1]);
    close(gopipe[0]);

    // The child is waiting on the go pipe: attach what must see the exec.
    std::optional<Tracer> tracer;
    bool spawn_ok = !h.on_spawn || h.on_spawn(pid);
    if (spawn_ok && o.capture) {
        tracer.emplace(pid);
        if (!tracer->seize()) {
            fprintf(stderr, "[pctsched] ptrace seize: %s\n", strerror(errno));
            spawn_ok = false;
        }
    }
    if (!spawn_ok) {
        close(gopipe[1]);  // child sees EOF and exits
        close(errpipe[0]);
        kill(pid, SIGKILL);
        waitpid(pid, nullptr, __WALL);
        return {Outcome::SetupFailed, 0};
    }
    if (write(gopipe[1], "g", 1) != 1) { /* child already gone: errpipe tells */ }
    close(gopipe[1]);

    char errbuf[256] = {};
    ssize_t n = read(errpipe[0], errbuf, sizeof(errbuf) - 1);
    close(errpipe[0]);
    if (n > 0) {
        fprintf(stderr, "[pctsched] child setup failed: %s\n", errbuf);
        if (tracer) tracer->release();
        waitpid(pid, nullptr, __WALL);
        tick();
        return {Outcome::SetupFailed, 0};
    }

    HangClock hc(o, pid);
    bool hung = false, exited = false;
    int status = 0, fatal_sig = 0;
    CrashPoint cp;

    if (tracer) {
        // Capture mode: poll the tracee often (each pending ptrace stop
        // holds a thread until we resume it).
        auto last_tick = clock_t_::now();
        for (;;) {
            if (tracer->pump(status, fatal_sig, cp)) {
                exited = fatal_sig == 0;
                break;
            }
            usleep(100);
            if (clock_t_::now() - last_tick >= std::chrono::milliseconds(o.tick_ms)) {
                last_tick = clock_t_::now();
                tick();
                if (hc.check()) {
                    hung = true;
                    tracer->release();
                    break;
                }
            }
        }
        if (fatal_sig) {
            wait_stopped(pid);
            if (h.on_capture) h.on_capture(pid, cp);
            kill(-pid, SIGKILL);
            waitpid(pid, nullptr, __WALL);
            kill(-pid, SIGKILL);
            tick();
            RunResult r{Outcome::Crash, fatal_sig};
            r.captured = true;
            return r;
        }
    } else {
        int pfd = pidfd_open_(pid);
        if (pfd >= 0) {
            pollfd p{pfd, POLLIN, 0};
            for (;;) {
                int r = poll(&p, 1, o.tick_ms);
                tick();
                if (r > 0) break;
                if (r < 0 && errno != EINTR) break;
                if (hc.check()) {
                    hung = true;
                    break;
                }
            }
            close(pfd);
        }
    }

    if (hung) {
        if (h.on_hang) h.on_hang(pid);
        kill(-pid, SIGKILL);
    }
    if (!exited) {
        while (waitpid(pid, &status, __WALL) < 0 && errno == EINTR) {
        }
    }
    kill(-pid, SIGKILL);  // reap anything the target left behind in its group
    tick();               // final drain: exit events land after waitpid

    if (hung) return {Outcome::Hang, 0, hc.quiesced};
    if (WIFSIGNALED(status)) return {Outcome::Crash, WTERMSIG(status)};
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0) return {Outcome::Error, WEXITSTATUS(status)};
    return {Outcome::Ok, 0};
}

}  // namespace pct
