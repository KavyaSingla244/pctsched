// pctsched: run a program pinned to one CPU under the pctsched sched_ext
// scheduler, once or many times, recording every scheduling decision and
// futex call into a flight-recorder trace.
//
//   sudo ./build/pctsched -- ./build/bench/lost_update
//   sudo ./build/pctsched --runs 500 --timeout 2 --trace-dir traces -- ./build/bench/toctou
//
// The scheduler is loaded once and stays attached across runs; per-run state
// is reset between runs. Traces are saved for failing runs by default
// (--save all to keep every run).

#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <string>
#include <string_view>

#include "launcher.hpp"
#include "scheduler.hpp"
#include "trace_format.hpp"

#ifndef PCT_BPF_OBJ
#define PCT_BPF_OBJ "pct.bpf.o"
#endif

using namespace pct;

namespace {

enum class SavePolicy { Failures, All, None };

struct Options {
    std::string obj_path = PCT_BPF_OBJ;
    int cpu = -1;  // default: last online CPU
    unsigned slice_us = 5000;
    unsigned runs = 1;
    double timeout_s = 5.0;
    unsigned ringbuf_mb = PCT_RINGBUF_DEFAULT_MB;
    bool keep_aslr = false;
    bool verbose = false;
    std::string trace_dir;
    SavePolicy save = SavePolicy::Failures;
    char **cmd = nullptr;
};

std::string read_scx_state() {
    std::ifstream f("/sys/kernel/sched_ext/state");
    std::string s;
    if (!f || !(f >> s)) return "unavailable";
    return s;
}

const char *exit_kind_name(int kind) {
    switch (kind) {
    case 0: return "NONE";
    case 1: return "DONE";
    case 64: return "UNREG (normal unload)";
    case 65: return "UNREG_BPF";
    case 66: return "UNREG_KERN";
    case 67: return "SYSRQ";
    case 1024: return "ERROR";
    case 1025: return "ERROR_BPF";
    case 1026: return "ERROR_STALL (watchdog)";
    default: return "unknown";
    }
}

int libbpf_print(enum libbpf_print_level level, const char *fmt, va_list ap) {
    if (level == LIBBPF_DEBUG) return 0;
    return vfprintf(stderr, fmt, ap);
}

void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [options] -- command [args...]\n"
            "  --cpu N            CPU to pin the target to (default: last online CPU)\n"
            "  --slice-us N       time slice per dispatch in microseconds (default 5000)\n"
            "  --runs N           run the command N times (default 1)\n"
            "  --timeout S        seconds before a run counts as a hang (default 5)\n"
            "  --trace-dir DIR    write flight-recorder traces here\n"
            "  --save WHICH       failures (default) | all | none\n"
            "  --ringbuf-mb N     ring buffer size, power of two (default %d)\n"
            "  --keep-aslr        do not disable address-space randomisation\n"
            "  --verbose          print the thread table for every run\n"
            "  --obj PATH         BPF object (default: build dir pct.bpf.o)\n",
            prog, PCT_RINGBUF_DEFAULT_MB);
}

bool parse_args(int argc, char **argv, Options &o) {
    for (int i = 1; i < argc; i++) {
        std::string_view a = argv[i];
        auto next = [&]() -> const char * { return i + 1 < argc ? argv[++i] : nullptr; };
        const char *v = nullptr;
        if (a == "--") {
            if (i + 1 >= argc) return false;
            o.cmd = &argv[i + 1];
            return true;
        } else if (a == "--cpu" && (v = next())) {
            o.cpu = atoi(v);
        } else if (a == "--slice-us" && (v = next())) {
            o.slice_us = strtoul(v, nullptr, 10);
        } else if (a == "--runs" && (v = next())) {
            o.runs = strtoul(v, nullptr, 10);
        } else if (a == "--timeout" && (v = next())) {
            o.timeout_s = atof(v);
        } else if (a == "--trace-dir" && (v = next())) {
            o.trace_dir = v;
        } else if (a == "--save" && (v = next())) {
            std::string_view s = v;
            if (s == "failures") o.save = SavePolicy::Failures;
            else if (s == "all") o.save = SavePolicy::All;
            else if (s == "none") o.save = SavePolicy::None;
            else return false;
        } else if (a == "--ringbuf-mb" && (v = next())) {
            o.ringbuf_mb = strtoul(v, nullptr, 10);
        } else if (a == "--obj" && (v = next())) {
            o.obj_path = v;
        } else if (a == "--keep-aslr") {
            o.keep_aslr = true;
        } else if (a == "--verbose") {
            o.verbose = true;
        } else {
            return false;
        }
    }
    return false;
}

std::string join_command(char **argv) {
    std::string s;
    for (char **a = argv; *a; a++) {
        if (!s.empty()) s += ' ';
        s += *a;
    }
    return s;
}

int64_t unix_now_ns() {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return int64_t{ts.tv_sec} * 1'000'000'000 + ts.tv_nsec;
}

void print_thread_table(const std::vector<pct_thread_info> &threads) {
    printf("  %-5s %-8s %-8s %8s %10s %12s\n", "ltid", "tid", "tgid", "runs", "preempted",
           "runtime_us");
    for (size_t i = 0; i < threads.size(); i++) {
        const auto &t = threads[i];
        printf("  %-5zu %-8d %-8d %8llu %10llu %12.1f\n", i, t.tid, t.tgid,
               (unsigned long long)t.nr_runs, (unsigned long long)t.nr_preempted,
               t.runtime_ns / 1000.0);
    }
}

}  // namespace

int main(int argc, char **argv) {
    Options o;
    if (!parse_args(argc, argv, o) || o.runs == 0 || o.ringbuf_mb == 0 ||
        (o.ringbuf_mb & (o.ringbuf_mb - 1)) != 0) {
        usage(argv[0]);
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);

    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (o.cpu < 0) o.cpu = static_cast<int>(ncpu - 1);
    if (o.cpu >= ncpu) {
        fprintf(stderr, "error: --cpu %d but only %ld CPUs online\n", o.cpu, ncpu);
        return 2;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "error: loading a sched_ext scheduler needs root (CAP_BPF + CAP_SYS_ADMIN)\n");
        return 1;
    }
    if (std::string st = read_scx_state(); st != "disabled") {
        fprintf(stderr, "error: sched_ext state is '%s'; another scheduler may be loaded\n",
                st.c_str());
        return 1;
    }
    if (!o.trace_dir.empty() && mkdir(o.trace_dir.c_str(), 0755) && errno != EEXIST) {
        fprintf(stderr, "error: mkdir %s: %s\n", o.trace_dir.c_str(), strerror(errno));
        return 1;
    }

    libbpf_set_print(libbpf_print);
    Scheduler sched;
    SchedulerConfig sc{o.obj_path, o.cpu, uint64_t{o.slice_us} * 1000, o.ringbuf_mb};
    if (!sched.load(sc) || !sched.attach()) return 1;
    printf("[pctsched] attached: cpu=%d slice=%uus runs=%u timeout=%.1fs aslr=%s ringbuf=%uMB\n",
           o.cpu, o.slice_us, o.runs, o.timeout_s, o.keep_aslr ? "on" : "off", o.ringbuf_mb);

    signal(SIGINT, SIG_IGN);  // Ctrl-C hits the target; we still detach cleanly

    const std::string command = join_command(o.cmd);
    LaunchOptions lo{o.cmd, o.cpu, o.timeout_s, o.keep_aslr, 5};
    unsigned counts[5] = {};
    long first_failure = -1;
    uint64_t total_switches = 0, total_threads = 0, total_events = 0;
    uint64_t wrong_cpu = 0, no_ctx = 0, dropped = 0, lost = 0;
    unsigned traces_saved = 0;
    bool ejected = false;
    auto t0 = std::chrono::steady_clock::now();

    for (unsigned run = 1; run <= o.runs; run++) {
        int64_t start_ns = unix_now_ns();
        RunResult r = run_target(lo, [&] { sched.drain(); });
        counts[static_cast<int>(r.outcome)]++;
        if (r.outcome != Outcome::Ok && first_failure < 0) first_failure = run;

        const pct_stats *s = sched.stats();
        if (!s) {
            fprintf(stderr, "error: reading stats: %s\n", strerror(errno));
            break;
        }
        std::vector<pct_event> events = sched.take_events();
        std::sort(events.begin(), events.end(),
                  [](const pct_event &a, const pct_event &b) { return a.seq < b.seq; });
        // seq is assigned only to records that made it into the ring buffer,
        // so every seq in [0, nr_events) must have arrived.
        uint64_t run_lost = s->nr_events > events.size() ? s->nr_events - events.size() : 0;

        total_switches += s->nr_switches;
        total_threads += s->nr_threads;
        total_events += events.size();
        wrong_cpu += s->nr_wrong_cpu;
        no_ctx += s->nr_no_ctx;
        dropped += s->nr_dropped;
        lost += run_lost;

        bool failed = r.outcome != Outcome::Ok;
        if (o.runs == 1 || o.verbose || failed) {
            printf("[run %u] %s", run, outcome_name(r.outcome));
            if (r.outcome == Outcome::Crash) printf(" (%s)", strsignal(r.code));
            if (r.outcome == Outcome::Error) printf(" (exit %d)", r.code);
            printf("  threads=%llu runs=%llu switches=%llu events=%zu dropped=%llu\n",
                   (unsigned long long)s->nr_threads, (unsigned long long)s->nr_runs,
                   (unsigned long long)s->nr_switches, events.size(),
                   (unsigned long long)s->nr_dropped);
            if (o.runs == 1 || o.verbose) print_thread_table(sched.threads(s->nr_threads));
        }

        bool save = !o.trace_dir.empty() &&
                    (o.save == SavePolicy::All || (o.save == SavePolicy::Failures && failed));
        if (save) {
            TraceHeader h{};
            h.nr_dropped = s->nr_dropped + run_lost;
            h.nr_threads = s->nr_threads;
            h.slice_ns = sc.slice_ns;
            h.target_cpu = o.cpu;
            h.run_index = run;
            h.outcome = static_cast<int32_t>(r.outcome);
            h.outcome_code = r.code;
            h.start_unix_ns = start_ns;
            snprintf(h.command, sizeof(h.command), "%s", command.c_str());
            char name[64];
            snprintf(name, sizeof(name), "/run-%06u-%s.pcttrace", run, outcome_name(r.outcome));
            std::string err;
            if (write_trace(o.trace_dir + name, h, events, &err)) {
                traces_saved++;
                if (o.runs == 1 || o.verbose || failed)
                    printf("  trace: %s%s (%zu events)\n", o.trace_dir.c_str(), name,
                           events.size());
            } else {
                fprintf(stderr, "error: writing trace: %s\n", err.c_str());
            }
        }

        if (s->exit.kind != 0) {
            fprintf(stderr, "[pctsched] scheduler was ejected during run %u: %s: %s %s\n", run,
                    exit_kind_name(s->exit.kind), s->exit.reason, s->exit.msg);
            ejected = true;
            break;
        }
        if (r.outcome == Outcome::SetupFailed) break;
        if (!sched.reset(s->nr_threads)) {
            fprintf(stderr, "error: resetting stats: %s\n", strerror(errno));
            break;
        }
    }

    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    unsigned done = 0;
    for (unsigned c : counts) done += c;

    sched.detach();
    const pct_stats *s = sched.stats();
    printf("\n[pctsched] %u runs in %.1fs: ok=%u crash=%u hang=%u error=%u setup-failed=%u\n",
           done, secs, counts[0], counts[1], counts[2], counts[3], counts[4]);
    if (done) {
        printf("[pctsched] failure rate %.2f%%, first failure at run %ld\n",
               100.0 * (done - counts[0]) / done, first_failure);
        printf("[pctsched] avg threads/run %.1f, avg thread switches/run %.1f, avg events/run %.1f\n",
               double(total_threads) / done, double(total_switches) / done,
               double(total_events) / done);
    }
    if (!o.trace_dir.empty())
        printf("[pctsched] traces saved: %u in %s\n", traces_saved, o.trace_dir.c_str());
    printf("[pctsched] invariants: wrong_cpu=%llu no_ctx=%llu (must be 0)\n",
           (unsigned long long)wrong_cpu, (unsigned long long)no_ctx);
    printf("[pctsched] trace completeness: dropped=%llu lost=%llu (0 = every event recorded)\n",
           (unsigned long long)dropped, (unsigned long long)lost);
    if (s && !ejected)
        printf("[pctsched] detached: %s, state now %s\n", exit_kind_name(s->exit.kind),
               read_scx_state().c_str());

    bool ok = !ejected && wrong_cpu == 0 && no_ctx == 0 && counts[4] == 0;
    printf("[pctsched] %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
