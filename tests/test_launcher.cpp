// Launcher without sched_ext (no root): outcomes, early hang detection, and
// capture mode freezing a crashed process at its fatal signal.
#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "inspect.hpp"
#include "launcher.hpp"
#include "symbolize.hpp"

using namespace pct;

static int failures = 0;
#define CHECK(cond, ...)                                         \
    do {                                                         \
        if (!(cond)) {                                           \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                        \
            fprintf(stderr, "\n");                               \
            failures++;                                          \
        }                                                        \
    } while (0)

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    std::string exe = argv[1];
    Symbolizer sym;
    sym.add_program(exe);

    auto launch = [&](const char *mode, bool capture, std::string *top_fn, bool *spawned,
                      bool *hang_seen) {
        char *args[] = {const_cast<char *>(exe.c_str()), const_cast<char *>(mode), nullptr};
        LaunchOptions o;
        o.argv = args;
        o.cpu = 0;
        o.timeout_s = 2;
        o.sched_ext = false;
        o.capture = capture;
        LaunchHooks h;
        h.on_spawn = [&](pid_t) {
            if (spawned) *spawned = true;
            return true;
        };
        h.on_hang = [&](pid_t) {
            if (hang_seen) *hang_seen = true;
        };
        h.on_capture = [&](pid_t pid, const CrashPoint &cp) {
            std::vector<Frame> st = stack_from_regs(pid, cp.ip, cp.sp, cp.bp, sym);
            for (const Frame &f : st)
                if (f.file == "hang_targets" && top_fn && top_fn->empty()) *top_fn = f.function;
            printf("  captured %s in tid %d, %zu frames, innermost %s\n", sigabbrev_np(cp.sig),
                   cp.tid, st.size(), st.empty() ? "-" : st[0].str().c_str());
        };
        return run_target(o, h);
    };

    {
        bool spawned = false;
        RunResult r = launch("ok", false, nullptr, &spawned, nullptr);
        printf("ok: outcome %s\n", outcome_name(r.outcome));
        CHECK(r.outcome == Outcome::Ok && spawned, "ok run");
    }
    {
        RunResult r = launch("segv", false, nullptr, nullptr, nullptr);
        printf("segv: outcome %s sig %d\n", outcome_name(r.outcome), r.code);
        CHECK(r.outcome == Outcome::Crash && r.code == SIGSEGV && !r.captured, "segv run");
    }
    {
        bool hang = false;
        RunResult r = launch("deadlock", false, nullptr, nullptr, &hang);
        printf("deadlock: outcome %s quiesced %d\n", outcome_name(r.outcome), r.quiesced);
        CHECK(r.outcome == Outcome::Hang && r.quiesced && hang, "deadlock early hang");
    }
    for (const char *mode : {"segv", "abort"}) {
        std::string fn;
        RunResult r = launch(mode, true, &fn, nullptr, nullptr);
        printf("%s (capture): outcome %s captured %d user function %s\n", mode,
               outcome_name(r.outcome), r.captured, fn.c_str());
        CHECK(r.outcome == Outcome::Crash && r.captured, "%s capture", mode);
        CHECK(fn == (std::string(mode) == "segv" ? "deref_null" : "call_abort"), "%s function '%s'",
              mode, fn.c_str());
    }
    {
        RunResult r = launch("ok", true, nullptr, nullptr, nullptr);
        printf("ok (capture): outcome %s\n", outcome_name(r.outcome));
        CHECK(r.outcome == Outcome::Ok && !r.captured, "ok capture");
    }
    {
        bool hang = false;
        RunResult r = launch("deadlock", true, nullptr, nullptr, &hang);
        printf("deadlock (capture): outcome %s quiesced %d\n", outcome_name(r.outcome), r.quiesced);
        CHECK(r.outcome == Outcome::Hang && hang, "deadlock capture");
    }
    if (failures) fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
