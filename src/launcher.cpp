#include "launcher.hpp"

#include <optional>

#include "inspect.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/personality.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

#ifndef SCHED_EXT
#define SCHED_EXT 7
#endif

namespace pct {

namespace {

// glibc's <sys/pidfd.h> lacks extern "C" guards, so call the syscall directly.
int pidfd_open_(pid_t pid) { return static_cast<int>(syscall(SYS_pidfd_open, pid, 0)); }

// Child side: pin, disable ASLR, switch to SCHED_EXT, exec. Setup errors are
// reported through `errfd` (close-on-exec, so a successful exec sends nothing).
[[noreturn]] void child_exec(const LaunchOptions &o, int errfd) {
    auto fail = [&](const char *what) {
        int e = errno;
        dprintf(errfd, "%s: %s", what, strerror(e));
        _exit(127);
    };
    setpgid(0, 0);  // own process group, so a hang can be killed as a unit
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(o.cpu, &set);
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
    if (sched_setscheduler(0, SCHED_EXT, &sp)) fail("sched_setscheduler(SCHED_EXT)");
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

}  // namespace

RunResult run_target(const LaunchOptions &o, const std::function<void()> &on_tick,
                     const std::function<void(pid_t)> &on_hang) {
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC)) {
        perror("pipe2");
        return {Outcome::SetupFailed, errno};
    }
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return {Outcome::SetupFailed, errno};
    }
    if (pid == 0) {
        close(pipefd[0]);
        child_exec(o, pipefd[1]);
    }
    close(pipefd[1]);
    char errbuf[256] = {};
    ssize_t n = read(pipefd[0], errbuf, sizeof(errbuf) - 1);
    close(pipefd[0]);
    if (n > 0) {
        fprintf(stderr, "[pctsched] child setup failed: %s\n", errbuf);
        waitpid(pid, nullptr, 0);
        on_tick();
        return {Outcome::SetupFailed, 0};
    }

    // Exec succeeded: poll the pidfd in short ticks until exit or deadline.
    using clock = std::chrono::steady_clock;
    auto deadline = clock::now() + std::chrono::duration<double>(o.timeout_s);
    int pfd = pidfd_open_(pid);
    bool hung = false, extended = false, quiesced = false;
    std::optional<clock::time_point> stuck_since;
    if (pfd >= 0) {
        pollfd p{pfd, POLLIN, 0};
        for (;;) {
            int r = poll(&p, 1, o.tick_ms);
            on_tick();
            if (r > 0) break;
            if (r < 0 && errno != EINTR) break;
            // Early hang: all threads in untimed futex waits, continuously.
            // One sample could race with a wakeup in flight, so the state
            // must persist for quiesce_s.
            if (o.quiesce_s > 0) {
                if (all_threads_waiting(pid)) {
                    if (!stuck_since) stuck_since = clock::now();
                    if (clock::now() - *stuck_since >= std::chrono::duration<double>(o.quiesce_s)) {
                        hung = quiesced = true;
                        break;
                    }
                } else {
                    stuck_since.reset();
                }
            }
            if (clock::now() >= deadline) {
                // A crash whose core dump is still being written is not a hang.
                if (core_dumping(pid) && !extended) {
                    deadline = clock::now() + std::chrono::duration<double>(o.core_grace_s);
                    extended = true;
                    continue;
                }
                hung = true;
                break;
            }
        }
        close(pfd);
    }
    if (hung) {
        if (on_hang) on_hang(pid);
        kill(-pid, SIGKILL);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    kill(-pid, SIGKILL);  // reap anything the target left behind in its group
    on_tick();            // final drain: exit events land after waitpid

    if (hung) return {Outcome::Hang, 0, quiesced};
    if (WIFSIGNALED(status)) return {Outcome::Crash, WTERMSIG(status)};
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0) return {Outcome::Error, WEXITSTATUS(status)};
    return {Outcome::Ok, 0};
}

}  // namespace pct
