// pctsched: run a program pinned to one CPU under the pctsched sched_ext
// scheduler, once or many times, exploring thread interleavings with
// PCT-style random priorities and recording every scheduling decision.
//
//   sudo ./build/pctsched --runs 500 -- ./build/bench/toctou
//   sudo ./build/pctsched --depth 0 -- ./prog          # plain FIFO, no randomness
//   sudo ./build/pctsched --depth 2 --k 120 --run-seed 0x1234 -- ./prog   # rerun one seed
//
// The scheduler is loaded once and stays attached across runs; per-run state
// is reset between runs. Traces are saved for failing runs by default.

#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <random>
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
    // PCT
    unsigned depth = 3;
    uint64_t k = 0;             // 0 = calibrate
    unsigned calib_runs = 5;
    bool seed_given = false;
    uint64_t seed = 0;
    bool run_seed_given = false;
    uint64_t run_seed = 0;
    unsigned preempt_us = 20;   // 0 = no timer
    unsigned starve_ms = 20;
    uint64_t instr_period = 0;  // 0 = no instruction-count steps
    bool stop_on_failure = false;
    bool allow_core = false;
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
            "exploration:\n"
            "  --depth D          PCT bug depth: D-1 change points per run (default 3);\n"
            "                     1 = random priorities only, 0 = plain FIFO\n"
            "  --k K              steps change points are drawn from (default: calibrate)\n"
            "  --calib-runs N     calibration runs used to estimate K (default 5)\n"
            "  --seed S           session seed (default: from the clock)\n"
            "  --run-seed S       use this exact per-run seed for every run (replay a run)\n"
            "  --preempt-us N     mean preemption-timer interval (default 20; 0 = off)\n"
            "  --starve-ms N      starvation guard threshold (default 20; 0 = off)\n"
            "  --instr-period P   also take a step every P user instructions (hardware\n"
            "                     counter on the target CPU; default 0 = off)\n"
            "running:\n"
            "  --runs N           run the command N times (default 1)\n"
            "  --timeout S        seconds before a run counts as a hang (default 5)\n"
            "  --stop-on-failure  stop after the first failing run\n"
            "  --cpu N            CPU to pin the target to (default: last online CPU)\n"
            "  --slice-us N       time slice per dispatch in microseconds (default 5000)\n"
            "  --keep-aslr        do not disable address-space randomisation\n"
            "  --allow-core       let crashes write core dumps (default: core limit 0)\n"
            "recording:\n"
            "  --trace-dir DIR    write flight-recorder traces here\n"
            "  --save WHICH       failures (default) | all | none\n"
            "  --ringbuf-mb N     ring buffer size, power of two (default %d)\n"
            "  --verbose          print details for every run\n"
            "  --obj PATH         BPF object (default: build dir pct.bpf.o)\n",
            prog, PCT_RINGBUF_DEFAULT_MB);
}

bool parse_args(int argc, char **argv, Options &o) {
    for (int i = 1; i < argc; i++) {
        std::string_view a = argv[i];
        auto next = [&]() -> const char * { return i + 1 < argc ? argv[++i] : nullptr; };
        auto num = [](const char *v) { return strtoull(v, nullptr, 0); };  // accepts 0x...
        const char *v = nullptr;
        if (a == "--") {
            if (i + 1 >= argc) return false;
            o.cmd = &argv[i + 1];
            return true;
        } else if (a == "--cpu" && (v = next())) {
            o.cpu = atoi(v);
        } else if (a == "--slice-us" && (v = next())) {
            o.slice_us = num(v);
        } else if (a == "--runs" && (v = next())) {
            o.runs = num(v);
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
            o.ringbuf_mb = num(v);
        } else if (a == "--depth" && (v = next())) {
            o.depth = num(v);
        } else if (a == "--k" && (v = next())) {
            o.k = num(v);
        } else if (a == "--calib-runs" && (v = next())) {
            o.calib_runs = num(v);
        } else if (a == "--seed" && (v = next())) {
            o.seed = num(v);
            o.seed_given = true;
        } else if (a == "--run-seed" && (v = next())) {
            o.run_seed = num(v);
            o.run_seed_given = true;
        } else if (a == "--preempt-us" && (v = next())) {
            o.preempt_us = num(v);
        } else if (a == "--instr-period" && (v = next())) {
            o.instr_period = num(v);
        } else if (a == "--starve-ms" && (v = next())) {
            o.starve_ms = num(v);
        } else if (a == "--obj" && (v = next())) {
            o.obj_path = v;
        } else if (a == "--keep-aslr") {
            o.keep_aslr = true;
        } else if (a == "--verbose") {
            o.verbose = true;
        } else if (a == "--stop-on-failure") {
            o.stop_on_failure = true;
        } else if (a == "--allow-core") {
            o.allow_core = true;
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

uint64_t splitmix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

// Everything a run's randomness comes from is derived from its seed, so the
// same seed + k reproduces the same priorities and change points.
pct_run_ctl make_run_ctl(uint64_t run_seed, unsigned depth, uint64_t k) {
    pct_run_ctl ctl{};
    ctl.rng_prio = splitmix64(run_seed ^ 0x5052494FULL) | 1;   // "PRIO"
    ctl.rng_timer = splitmix64(run_seed ^ 0x54494D45ULL) | 1;  // "TIME"
    if (depth >= 2 && k > 0) {
        unsigned want = std::min<uint64_t>(depth - 1, k);
        std::mt19937_64 gen(run_seed);
        std::uniform_int_distribution<uint64_t> dist(1, k);
        std::vector<uint64_t> cps;
        while (cps.size() < want) {
            uint64_t c = dist(gen);
            if (std::find(cps.begin(), cps.end(), c) == cps.end()) cps.push_back(c);
        }
        std::sort(cps.begin(), cps.end());
        ctl.nr_change_points = cps.size();
        for (size_t i = 0; i < cps.size(); i++) ctl.change_points[i] = cps[i];
    }
    return ctl;
}

std::string cps_string(const pct_run_ctl &ctl) {
    std::string s = "[";
    for (u32 i = 0; i < ctl.nr_change_points; i++) {
        if (i) s += ",";
        s += std::to_string(ctl.change_points[i]);
    }
    return s + "]";
}

void print_thread_table(const std::vector<pct_thread_info> &threads) {
    printf("  %-5s %-8s %-11s %8s %10s %12s\n", "ltid", "tid", "prio", "runs", "preempted",
           "runtime_us");
    for (size_t i = 0; i < threads.size(); i++) {
        const auto &t = threads[i];
        printf("  %-5zu %-8d %-11llu %8llu %10llu %12.1f\n", i, t.tid,
               (unsigned long long)t.prio, (unsigned long long)t.nr_runs,
               (unsigned long long)t.nr_preempted, t.runtime_ns / 1000.0);
    }
}

struct Session {
    Options &o;
    Scheduler &sched;
    SchedulerConfig sc;
    std::string command;
    LaunchOptions lo;
    uint64_t prev_threads = 0;
    bool ejected = false;
};

struct RunRecord {
    RunResult result;
    pct_stats stats{};
    std::vector<pct_event> events;
    int64_t start_ns = 0;
};

// One run: install inputs, launch, collect stats and events.
bool do_run(Session &s, const pct_run_ctl &ctl, RunRecord &rec) {
    if (!s.sched.reset(s.prev_threads, ctl)) {
        fprintf(stderr, "error: resetting run state: %s\n", strerror(errno));
        return false;
    }
    rec.start_ns = unix_now_ns();
    rec.result = run_target(s.lo, [&] { s.sched.drain(); });
    const pct_stats *st = s.sched.stats();
    if (!st) {
        fprintf(stderr, "error: reading stats: %s\n", strerror(errno));
        return false;
    }
    rec.stats = *st;
    s.prev_threads = st->nr_threads;
    rec.events = s.sched.take_events();
    std::sort(rec.events.begin(), rec.events.end(),
              [](const pct_event &a, const pct_event &b) { return a.seq < b.seq; });
    if (st->exit.kind != 0) {
        fprintf(stderr, "[pctsched] scheduler was ejected: %s: %s %s\n",
                exit_kind_name(st->exit.kind), st->exit.reason, st->exit.msg);
        s.ejected = true;
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char **argv) {
    Options o;
    if (!parse_args(argc, argv, o) || o.runs == 0 || o.ringbuf_mb == 0 ||
        (o.ringbuf_mb & (o.ringbuf_mb - 1)) != 0 || o.depth > PCT_MAX_DEPTH) {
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
    if (!o.seed_given) o.seed = splitmix64(uint64_t(unix_now_ns()) ^ (uint64_t(getpid()) << 32));

    libbpf_set_print(libbpf_print);
    Scheduler sched;
    SchedulerConfig sc;
    sc.obj_path = o.obj_path;
    sc.target_cpu = o.cpu;
    sc.slice_ns = uint64_t{o.slice_us} * 1000;
    sc.ringbuf_mb = o.ringbuf_mb;
    sc.depth = o.depth;
    sc.preempt_ns = o.depth ? uint64_t{o.preempt_us} * 1000 : 0;
    sc.starve_ns = uint64_t{o.starve_ms} * 1'000'000;
    sc.instr_period = o.depth ? o.instr_period : 0;
    if (!sched.load(sc) || !sched.attach()) return 1;
    printf("[pctsched] attached: cpu=%d depth=%u preempt=%uus instr-period=%" PRIu64
           " starve=%ums slice=%uus seed=0x%016" PRIx64 " runs=%u timeout=%.1fs aslr=%s\n",
           o.cpu, o.depth, o.depth ? o.preempt_us : 0, sc.instr_period, o.starve_ms, o.slice_us,
           o.seed, o.runs,
           o.timeout_s, o.keep_aslr ? "on" : "off");

    signal(SIGINT, SIG_IGN);  // Ctrl-C hits the target; we still detach cleanly

    LaunchOptions lo;
    lo.argv = o.cmd;
    lo.cpu = o.cpu;
    lo.timeout_s = o.timeout_s;
    lo.keep_aslr = o.keep_aslr;
    lo.allow_core = o.allow_core;
    Session S{o, sched, sc, join_command(o.cmd), lo};

    // ---- calibration: estimate k, the number of steps in a run ----
    bool auto_k = o.depth >= 2 && o.k == 0;
    uint64_t k = o.k;
    if (auto_k) {
        unsigned calib_fail = 0;
        for (unsigned i = 0; i < std::max(1u, o.calib_runs); i++) {
            RunRecord rec;
            uint64_t cs = splitmix64(o.seed ^ 0xCA11B000ULL ^ i);
            if (!do_run(S, make_run_ctl(cs, 1, 0), rec)) return 1;  // no change points
            k = std::max<uint64_t>(k, rec.stats.nr_steps);
            if (rec.result.outcome != Outcome::Ok) calib_fail++;
        }
        k = std::max<uint64_t>(k, 1);
        printf("[pctsched] calibrated k=%" PRIu64 " steps over %u runs (%u failed without "
               "change points)\n",
               k, std::max(1u, o.calib_runs), calib_fail);
    }

    unsigned counts[5] = {};
    long first_failure = -1;
    uint64_t first_failure_seed = 0;
    pct_run_ctl first_failure_ctl{};
    uint64_t first_failure_k = 0;
    uint64_t tot_switches = 0, tot_threads = 0, tot_events = 0, tot_steps = 0, tot_hits = 0;
    uint64_t tot_starved = 0, tot_wakeup_preempts = 0, tot_timer_steps = 0;
    uint64_t tot_kept_prev = 0, tot_serial = 0, tot_create_steps = 0;
    uint64_t tot_instr_steps = 0, tot_instr_ignored = 0;
    uint64_t wrong_cpu = 0, no_ctx = 0, dropped = 0, lost = 0;
    unsigned traces_saved = 0, done = 0;
    auto t0 = std::chrono::steady_clock::now();

    for (unsigned run = 1; run <= o.runs; run++) {
        uint64_t run_seed = o.run_seed_given ? o.run_seed : splitmix64(o.seed + run);
        pct_run_ctl ctl = make_run_ctl(run_seed, o.depth, k);
        RunRecord rec;
        if (!do_run(S, ctl, rec)) break;
        done++;
        const RunResult &r = rec.result;
        const pct_stats &st = rec.stats;
        counts[static_cast<int>(r.outcome)]++;
        bool failed = r.outcome != Outcome::Ok;
        if (failed && first_failure < 0) {
            first_failure = run;
            first_failure_seed = run_seed;
            first_failure_ctl = ctl;
            first_failure_k = k;
        }

        // seq is assigned only to records that made it into the ring buffer,
        // so every seq in [0, nr_events) must have arrived.
        uint64_t run_lost = st.nr_events > rec.events.size() ? st.nr_events - rec.events.size() : 0;
        tot_switches += st.nr_switches;
        tot_threads += st.nr_threads;
        tot_events += rec.events.size();
        tot_steps += st.nr_steps;
        tot_timer_steps += st.nr_timer_steps;
        tot_hits += st.nr_change_points_hit;
        tot_starved += st.nr_starved;
        tot_wakeup_preempts += st.nr_wakeup_preempts;
        tot_kept_prev += st.nr_kept_prev;
        tot_serial += st.nr_serial_points;
        tot_create_steps += st.nr_create_steps;
        tot_instr_steps += st.nr_instr_steps;
        tot_instr_ignored += st.nr_instr_ignored;
        wrong_cpu += st.nr_wrong_cpu;
        no_ctx += st.nr_no_ctx;
        dropped += st.nr_dropped;
        lost += run_lost;

        if (o.runs == 1 || o.verbose || failed) {
            printf("[run %u] %s", run, outcome_name(r.outcome));
            if (r.outcome == Outcome::Crash) printf(" (%s)", strsignal(r.code));
            if (r.outcome == Outcome::Error) printf(" (exit %d)", r.code);
            printf("  seed=0x%016" PRIx64 " k=%" PRIu64 " cps=%s steps=%llu hits=%llu "
                   "threads=%llu switches=%llu starved=%llu\n",
                   run_seed, k, cps_string(ctl).c_str(), (unsigned long long)st.nr_steps,
                   (unsigned long long)st.nr_change_points_hit, (unsigned long long)st.nr_threads,
                   (unsigned long long)st.nr_switches, (unsigned long long)st.nr_starved);
            if (o.runs == 1 || o.verbose) print_thread_table(sched.threads(st.nr_threads));
        }

        bool save = !o.trace_dir.empty() &&
                    (o.save == SavePolicy::All || (o.save == SavePolicy::Failures && failed));
        if (save) {
            TraceHeader h{};
            h.nr_dropped = st.nr_dropped + run_lost;
            h.nr_threads = st.nr_threads;
            h.slice_ns = sc.slice_ns;
            h.seed = run_seed;
            h.target_cpu = o.cpu;
            h.run_index = run;
            h.outcome = static_cast<int32_t>(r.outcome);
            h.outcome_code = r.code;
            h.start_unix_ns = rec.start_ns;
            snprintf(h.command, sizeof(h.command), "%s", S.command.c_str());
            h.session_seed = o.seed;
            h.depth = o.depth;
            h.nr_change_points = ctl.nr_change_points;
            h.k = k;
            for (u32 i = 0; i < ctl.nr_change_points; i++) h.change_points[i] = ctl.change_points[i];
            h.preempt_ns = sc.preempt_ns;
            h.starve_ns = sc.starve_ns;
            h.nr_steps = st.nr_steps;
            h.nr_change_points_hit = st.nr_change_points_hit;
            h.instr_period = sc.instr_period;
            char name[64];
            snprintf(name, sizeof(name), "/run-%06u-%s.pcttrace", run, outcome_name(r.outcome));
            std::string err;
            if (write_trace(o.trace_dir + name, h, rec.events, &err)) {
                traces_saved++;
                if (o.runs == 1 || o.verbose || failed)
                    printf("  trace: %s%s (%zu events)\n", o.trace_dir.c_str(), name,
                           rec.events.size());
            } else {
                fprintf(stderr, "error: writing trace: %s\n", err.c_str());
            }
        }

        if (auto_k) k = std::max<uint64_t>(k, st.nr_steps);  // k tracks the largest run seen
        if (r.outcome == Outcome::SetupFailed) break;
        if (failed && o.stop_on_failure) break;
    }

    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    sched.detach();
    const pct_stats *fin = sched.stats();

    printf("\n[pctsched] %u runs in %.1fs: ok=%u crash=%u hang=%u error=%u setup-failed=%u\n",
           done, secs, counts[0], counts[1], counts[2], counts[3], counts[4]);
    if (done) {
        printf("[pctsched] failure rate %.2f%%, first failure at run %ld\n",
               100.0 * (done - counts[0]) / done, first_failure);
        printf("[pctsched] per run: threads %.1f, switches %.1f, events %.1f, steps %.1f "
               "(timer %.1f), change points hit %.2f\n",
               double(tot_threads) / done, double(tot_switches) / done, double(tot_events) / done,
               double(tot_steps) / done, double(tot_timer_steps) / done, double(tot_hits) / done);
        printf("[pctsched] per run: thread-creation steps %.1f, instruction steps %.1f "
               "(ignored overflows %.1f), single-thread points skipped %.1f\n",
               double(tot_create_steps) / done, double(tot_instr_steps) / done,
               double(tot_instr_ignored) / done, double(tot_serial) / done);
        printf("[pctsched] totals: starvation demotions %" PRIu64 ", wakeup preemptions %" PRIu64
               ", runner kept at slice end %" PRIu64 "\n",
               tot_starved, tot_wakeup_preempts, tot_kept_prev);
    }
    if (first_failure > 0) {
        printf("[pctsched] rerun the first failure with:\n  pctsched --depth %u --k %" PRIu64
               " --run-seed 0x%016" PRIx64 " --preempt-us %u --instr-period %" PRIu64 " -- %s\n"
               "  (change points %s; timer steps are wall-clock based, so a rerun is likely "
               "but not certain to fail the same way)\n",
               o.depth, first_failure_k, first_failure_seed, o.preempt_us, sc.instr_period,
               S.command.c_str(),
               cps_string(first_failure_ctl).c_str());
    }
    if (!o.trace_dir.empty())
        printf("[pctsched] traces saved: %u in %s\n", traces_saved, o.trace_dir.c_str());
    printf("[pctsched] invariants: wrong_cpu=%llu no_ctx=%llu (must be 0)\n",
           (unsigned long long)wrong_cpu, (unsigned long long)no_ctx);
    printf("[pctsched] trace completeness: dropped=%llu lost=%llu (0 = every event recorded)\n",
           (unsigned long long)dropped, (unsigned long long)lost);
    if (fin && !S.ejected)
        printf("[pctsched] detached: %s, state now %s\n", exit_kind_name(fin->exit.kind),
               read_scx_state().c_str());

    bool ok = !S.ejected && wrong_cpu == 0 && no_ctx == 0 && counts[4] == 0;
    printf("[pctsched] %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
