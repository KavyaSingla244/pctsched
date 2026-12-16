// Hang inspection on deterministically stuck programs (no root needed: the
// test is the targets' parent, so it may ptrace them).
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "inspect.hpp"
#include "symbolize.hpp"

using namespace pct;

static int failures = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                 \
            fprintf(stderr, "\n");                        \
            failures++;                                   \
        }                                                 \
    } while (0)

static void case_(const std::string &exe, const char *mode, bool expect_waiting, HangKind kind,
                  const char *expect_sig) {
    pid_t pid = fork();
    if (pid == 0) {
        execl(exe.c_str(), exe.c_str(), mode, (char *)nullptr);
        _exit(127);
    }
    usleep(300000);  // let it get stuck
    bool waiting = all_threads_waiting(pid);
    Symbolizer sym;
    sym.add_program(exe);
    HangReport r = inspect_hang(pid, sym, exe);
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    printf("--- %s: all_threads_waiting=%d\n%s  signature: %s\n", mode, waiting,
           r.describe().c_str(), r.signature().c_str());
    CHECK(waiting == expect_waiting, "%s: all_threads_waiting=%d", mode, waiting);
    CHECK(r.kind == kind, "%s: kind %s, expected %s", mode, hang_kind_name(r.kind),
          hang_kind_name(kind));
    CHECK(r.signature() == expect_sig, "%s: signature '%s', expected '%s'", mode,
          r.signature().c_str(), expect_sig);
}

__attribute__((noinline)) void marker_function() { asm volatile(""); }

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <path to hang_targets>\n", argv[0]);
        return 2;
    }
    std::string exe = argv[1];

    // Symbolizing our own code address through /proc/self/maps.
    {
        Symbolizer sym;
        ProcessMaps maps;
        maps.load(getpid());
        std::string path;
        uint64_t off = 0;
        bool ok = maps.locate(reinterpret_cast<uint64_t>(&marker_function), path, off);
        Frame f = ok ? sym.from_file_offset(path, off, false) : Frame{};
        printf("self: %s\n", f.str().c_str());
        CHECK(ok && f.function == "_Z15marker_functionv", "self symbol: %s", f.function.c_str());
        CHECK(f.source.find("test_inspect.cpp:") == 0, "self line: '%s'", f.source.c_str());
    }

    case_(exe, "deadlock", true, HangKind::Deadlock, "deadlock take_a_then_b@lock_b take_b_then_a@lock_a");
    case_(exe, "lostwakeup", true, HangKind::AllBlocked, "all-blocked main@join wait_for_ready@ready_cond");
    case_(exe, "spin", false, HangKind::Spinning, "spinning main@join spin_forever@running");
    case_(exe, "sleep", false, HangKind::Slow, "slow main@join sleep_long@blocked");
    if (failures) fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
