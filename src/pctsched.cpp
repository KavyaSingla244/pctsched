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
#include <sstream>
#include <climits>

#include <linux/perf_event.h>
#include <sys/syscall.h>

#include <map>
#include <optional>

#include "inspect.hpp"
#include "launcher.hpp"
#include "scheduler.hpp"
#include "symbolize.hpp"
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
    long preempt_opt = -1;       // --preempt-us; -1 = auto (20 if no instruction steps, else 0)
    unsigned preempt_us = 0;     // resolved
    unsigned starve_ms = 20;
    uint64_t instr_period = 1000;  // 0 = no instruction-count steps
    double k_quantile = 1.0;     // k = this quantile of recent runs' step counts (1 = largest)
    double quiesce_ms = 50;      // early hang detection; 0 = off
    std::string json_path;
    unsigned nr_cpus = 1;        // --cpus N: the last N online CPUs (Phase 6)
    std::vector<int> cpus;       // --cpu-list, or resolved from --cpu / --cpus
    bool instr_per_cpu = true;   // --instr-scope: cpu (default) or thread; see phase5.md
    unsigned reproduce = 0;      // rerun each sampled seed this many times
    unsigned reproduce_max = 10; // how many failing (and passing) seeds to sample
    std::string replay_path;     // rerun the run recorded in this trace
    std::string core_dir;        // capture mode: write a core file per failure here
    std::vector<std::string> replay_argv_store;
    std::vector<char *> replay_argv;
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
            "  --k-quantile Q     auto k = Q-quantile of recent runs' step counts\n"
            "                     (default 1 = the largest; see eval/results/phase4.md)\n"
            "  --instr-period P   take a step every P user instructions retired while a\n"
            "                     target thread runs (hardware counter; default 1000, 0 = off)\n"
            "  --instr-scope S    cpu (default): one counter for the target CPU;\n"
            "                     thread: each thread counts its own user instructions\n"
            "  --preempt-us N     mean preemption-timer interval (default: 0 with\n"
            "                     instruction steps, else 20; 0 = off)\n"
            "  --starve-ms N      starvation guard threshold (default 20; 0 = off)\n"
            "running:\n"
            "  --runs N           run the command N times (default 1)\n"
            "  --timeout S        seconds before a run counts as a hang (default 5)\n"
            "  --quiesce-ms N     end a run as a hang once every thread has sat in an\n"
            "                     untimed futex wait this long (default 50; 0 = off)\n"
            "  --stop-on-failure  stop after the first failing run\n"
            "  --cpu N            CPU to pin the target to (default: last online CPU)\n"
            "  --cpus N           multi-core mode: run the target on the last N CPUs,\n"
            "                     the N highest-priority threads in parallel (max %d)\n"
            "  --cpu-list A,B,..  multi-core mode on these CPUs\n"
            "  --slice-us N       time slice per dispatch in microseconds (default 5000)\n"
            "  --keep-aslr        do not disable address-space randomisation\n"
            "  --allow-core       let crashes write core dumps (default: core limit 0)\n"
            "recording:\n"
            "  --trace-dir DIR    write flight-recorder traces here\n"
            "  --save WHICH       failures (default) | all | none\n"
            "  --ringbuf-mb N     ring buffer size, power of two (default %d)\n"
            "  --verbose          print details for every run\n"
            "  --json PATH        write a machine-readable summary (failure buckets)\n"
            "replay:\n"
            "  --replay TRACE     rerun the run a trace recorded (its command, seed,\n"
            "                     change points and settings); with --runs N, N times\n"
            "  --reproduce N      after the session, rerun up to --reproduce-max failing\n"
            "                     and passing seeds N times each and report how often\n"
            "                     the same outcome comes back\n"
            "  --reproduce-max M  seeds sampled per kind for --reproduce (default 10)\n"
            "  --core-dir DIR     trace the target with ptrace: a crash stops it and a\n"
            "                     core file is written here (hangs too); open it with\n"
            "                     gdb <program> <core>. Perturbs timing slightly.\n"
            "  --obj PATH         BPF object (default: build dir pct.bpf.o)\n",
            prog, PCT_MAX_CPUS, PCT_RINGBUF_DEFAULT_MB);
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
        } else if (a == "--cpus" && (v = next())) {
            o.nr_cpus = num(v);
        } else if (a == "--cpu-list" && (v = next())) {
            std::string list = v;
            size_t pos = 0;
            while (pos < list.size()) {
                size_t end = list.find(',', pos);
                if (end == std::string::npos) end = list.size();
                o.cpus.push_back(atoi(list.substr(pos, end - pos).c_str()));
                pos = end + 1;
            }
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
            o.preempt_opt = static_cast<long>(num(v));
        } else if (a == "--k-quantile" && (v = next())) {
            o.k_quantile = atof(v);
        } else if (a == "--quiesce-ms" && (v = next())) {
            o.quiesce_ms = atof(v);
        } else if (a == "--json" && (v = next())) {
            o.json_path = v;
        } else if (a == "--instr-scope" && (v = next())) {
            std::string_view sv = v;
            if (sv == "cpu") o.instr_per_cpu = true;
            else if (sv == "thread") o.instr_per_cpu = false;
            else return false;
        } else if (a == "--reproduce" && (v = next())) {
            o.reproduce = num(v);
        } else if (a == "--reproduce-max" && (v = next())) {
            o.reproduce_max = num(v);
        } else if (a == "--replay" && (v = next())) {
            o.replay_path = v;
        } else if (a == "--core-dir" && (v = next())) {
            o.core_dir = v;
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
    return !o.replay_path.empty();  // --replay takes the command from the trace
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

// ---- failure analysis ----

// Absolute path of the program to run (argv[0] may be relative or on PATH).
std::string find_exe(const char *cmd) {
    auto resolve = [](const std::string &p) -> std::string {
        char buf[PATH_MAX];
        return realpath(p.c_str(), buf) ? std::string(buf) : std::string();
    };
    if (strchr(cmd, '/')) return resolve(cmd);
    const char *path = getenv("PATH");
    std::string dirs = path ? path : "/usr/bin:/bin";
    size_t pos = 0;
    while (pos <= dirs.size()) {
        size_t end = dirs.find(':', pos);
        if (end == std::string::npos) end = dirs.size();
        std::string cand = dirs.substr(pos, end - pos) + "/" + cmd;
        if (access(cand.c_str(), X_OK) == 0) return resolve(cand);
        pos = end + 1;
    }
    return "";
}

// Can we count user instructions on `cpu`? (No PMU in many VMs.)
bool pmu_available(int cpu) {
    perf_event_attr a{};
    a.size = sizeof(a);
    a.type = PERF_TYPE_HARDWARE;
    a.config = PERF_COUNT_HW_INSTRUCTIONS;
    a.exclude_kernel = 1;
    a.exclude_hv = 1;
    a.disabled = 1;
    int fd = static_cast<int>(syscall(SYS_perf_event_open, &a, -1, cpu, -1, PERF_FLAG_FD_CLOEXEC));
    if (fd < 0) return false;
    close(fd);
    return true;
}

std::string sig_name(int sig) {
    const char *abbrev = sigabbrev_np(sig);
    return abbrev ? std::string("SIG") + abbrev : "signal " + std::to_string(sig);
}

struct Failure {
    std::string signature;  // bucket key: stable across runs
    std::string detail;     // human-readable, printed once per bucket
};

// What a crash looked like, from either source: the BPF signal hook
// (exploration) or the ptrace tracer (capture mode).
struct CrashInfo {
    bool valid = false;
    int sig = 0;
    int ltid = -1;
    pid_t tid = 0;
    uint64_t fault_addr = 0;
    std::vector<Frame> frames;
};

CrashInfo crash_from_bpf(const pct_crash &c, Symbolizer &sym) {
    CrashInfo ci;
    if (!c.valid) return ci;
    ci.valid = true;
    ci.sig = c.sig;
    ci.ltid = c.ltid;
    ci.tid = c.tid;
    ci.fault_addr = c.fault_addr;
    for (u32 i = 0; i < c.nr_frames && i < PCT_CRASH_FRAMES; i++) {
        const pct_frame &pf = c.frames[i];
        if (pf.status == 1) {
            ci.frames.push_back(sym.from_build_id(pf.build_id, pf.offset_or_ip, i > 0));
        } else if (pf.status == 2) {  // no build-id available: raw address
            Frame fr;
            fr.file = "?";
            fr.function = "?";
            fr.vaddr = pf.offset_or_ip;
            ci.frames.push_back(fr);
        }
    }
    return ci;
}

Failure analyze_crash(int sig, const CrashInfo &c, const std::string &exe_base) {
    Failure f;
    f.signature = "crash " + sig_name(sig);
    if (!c.valid) {
        f.detail = "  (no stack: the fatal signal was not observed by the scheduler)\n";
        return f;
    }
    const std::vector<Frame> &frames = c.frames;
    // Signature: the innermost frames in the program itself (skipping libc's
    // abort/raise machinery), else the innermost named frames anywhere.
    std::vector<std::string> fns;
    for (const Frame &fr : frames)
        if (fr.known && fr.file == exe_base && fns.size() < 3) fns.push_back(fr.function);
    if (fns.empty())
        for (const Frame &fr : frames)
            if (fr.known && fns.size() < 3) fns.push_back(fr.function);
    for (size_t i = 0; i < fns.size(); i++) f.signature += (i ? " < " : " in ") + fns[i];

    char b[160];
    snprintf(b, sizeof(b), "  %s in thread %d (tid %d)", sig_name(c.sig).c_str(), c.ltid,
             static_cast<int>(c.tid));
    f.detail = b;
    if (c.sig == SIGSEGV || c.sig == SIGBUS) {
        snprintf(b, sizeof(b), ", fault address 0x%llx", (unsigned long long)c.fault_addr);
        f.detail += b;
    }
    f.detail += "\n";
    for (size_t i = 0; i < frames.size() && i < 12; i++)
        f.detail += "      " + frames[i].str() + "\n";
    return f;
}

Failure analyze_hang(const std::optional<HangReport> &h, bool quiesced) {
    Failure f;
    if (!h) {
        f.signature = "hang (not inspected)";
        return f;
    }
    f.signature = "hang " + h->signature();
    f.detail = std::string("  ") + (quiesced ? "detected early: every thread in an untimed futex wait\n"
                                             : "hit the timeout\n");
    std::istringstream in(h->describe());
    std::string line;
    while (std::getline(in, line)) f.detail += "  " + line + "\n";
    return f;
}

// Failures grouped by signature.
struct Bucket {
    unsigned id = 0, count = 0, first_run = 0;
    std::string signature, detail;
    uint64_t seed = 0, k = 0;
    pct_run_ctl ctl{};
};

uint64_t quantile(std::vector<uint64_t> v, double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    size_t i = static_cast<size_t>(std::clamp(q, 0.0, 1.0) * (v.size() - 1) + 0.5);
    return v[std::min(i, v.size() - 1)];
}

std::string json_escape(const std::string &s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\', o += c;
        else if (c == '\n') o += "\\n";
        else if (static_cast<unsigned char>(c) < 0x20) o += ' ';
        else o += c;
    }
    return o;
}

struct Session {
    Options &o;
    Scheduler &sched;
    SchedulerConfig sc;
    std::string command;
    LaunchOptions lo;
    Symbolizer &sym;
    std::string exe;
    std::string exe_base;
    uint64_t prev_threads = 0;
    bool ejected = false;
    unsigned core_seq = 0;
    bool want_core = true;  // off for calibration and reproduction reruns
};

struct RunRecord {
    RunResult result;
    pct_stats stats{};
    std::vector<pct_event> events;
    int64_t start_ns = 0;
    CrashInfo crash;
    std::optional<HangReport> hang;
    std::string core_path;  // capture mode
    Failure failure;        // signature empty when the run passed
};

// gcore a (stopped or stuck) process into DIR/core-NNNN; returns the path.
std::string write_core(const std::string &dir, unsigned seq, pid_t pid) {
    char prefix[64];
    snprintf(prefix, sizeof(prefix), "/core-%04u", seq);
    std::string cmd = "gcore -o '" + dir + prefix + "' " + std::to_string(pid) + " >/dev/null 2>&1";
    if (system(cmd.c_str()) != 0) return "";
    return dir + prefix + "." + std::to_string(pid);
}

// One run: install inputs, launch, collect stats and events.
bool do_run(Session &s, const pct_run_ctl &ctl, RunRecord &rec) {
    if (!s.sched.reset(s.prev_threads, ctl)) {
        fprintf(stderr, "error: resetting run state: %s\n", strerror(errno));
        return false;
    }
    rec.start_ns = unix_now_ns();
    LaunchHooks hooks;
    hooks.on_tick = [&] { s.sched.drain(); };
    hooks.on_spawn = [&](pid_t pid) { return s.sched.begin_target(pid); };
    hooks.on_hang = [&](pid_t pid) {
        rec.hang = inspect_hang(pid, s.sym, s.exe);
        if (s.want_core && !s.o.core_dir.empty())
            rec.core_path = write_core(s.o.core_dir, ++s.core_seq, pid);
    };
    hooks.on_capture = [&](pid_t pid, const CrashPoint &cp) {
        rec.crash.valid = true;
        rec.crash.sig = cp.sig;
        rec.crash.tid = cp.tid;
        rec.crash.fault_addr = cp.fault_addr;
        rec.crash.frames = stack_from_regs(pid, cp.ip, cp.sp, cp.bp, s.sym);
        if (s.want_core && !s.o.core_dir.empty())
            rec.core_path = write_core(s.o.core_dir, ++s.core_seq, pid);
    };
    rec.result = run_target(s.lo, hooks);
    s.sched.end_target();
    const pct_stats *st = s.sched.stats();
    if (!st) {
        fprintf(stderr, "error: reading stats: %s\n", strerror(errno));
        return false;
    }
    rec.stats = *st;
    s.prev_threads = st->nr_threads;
    if (rec.result.outcome == Outcome::Crash && !rec.result.captured) {
        pct_crash c{};
        if (s.sched.crash(c)) rec.crash = crash_from_bpf(c, s.sym);
    }
    if (rec.crash.valid && rec.crash.ltid < 0) {  // captured: find the thread's ltid
        std::vector<pct_thread_info> ts = s.sched.threads(st->nr_threads);
        for (size_t i = 0; i < ts.size(); i++)
            if (ts[i].tid == rec.crash.tid) rec.crash.ltid = static_cast<int>(i);
    }
    const RunResult &r = rec.result;
    if (r.outcome == Outcome::Crash) rec.failure = analyze_crash(r.code, rec.crash, s.exe_base);
    else if (r.outcome == Outcome::Hang) rec.failure = analyze_hang(rec.hang, r.quiesced);
    else if (r.outcome == Outcome::Error) rec.failure.signature = "exit " + std::to_string(r.code);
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

    // --replay: the trace header supplies the command and every setting that
    // shapes the schedule; the per-run seed + k rebuild the same priorities
    // and change points.
    std::string replay_sig;
    if (!o.replay_path.empty()) {
        Trace t;
        std::string err;
        if (!read_trace(o.replay_path, t, &err)) {
            fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        const TraceHeader &h = t.hdr;
        std::istringstream words(std::string(h.command, strnlen(h.command, sizeof(h.command))));
        for (std::string w; words >> w;) o.replay_argv_store.push_back(w);
        if (o.replay_argv_store.empty()) {
            fprintf(stderr, "error: %s records no command\n", o.replay_path.c_str());
            return 1;
        }
        for (std::string &w : o.replay_argv_store) o.replay_argv.push_back(w.data());
        o.replay_argv.push_back(nullptr);
        o.cmd = o.replay_argv.data();
        o.depth = h.depth;
        o.k = h.k;
        o.run_seed = h.seed;
        o.run_seed_given = true;
        o.seed = h.session_seed;
        o.seed_given = true;
        o.instr_period = h.instr_period;
        o.preempt_opt = static_cast<long>(h.preempt_ns / 1000);
        o.starve_ms = static_cast<unsigned>(h.starve_ns / 1'000'000);
        o.slice_us = static_cast<unsigned>(h.slice_ns / 1000);
        o.instr_per_cpu = h.version >= 5 ? !h.instr_per_thread : true;
        if (o.cpus.empty() && o.cpu < 0) {
            if (h.version >= 6 && h.nr_cpus > 1)
                for (uint32_t i = 0; i < h.nr_cpus && i < PCT_MAX_CPUS; i++) o.cpus.push_back(h.cpus[i]);
            else
                o.cpu = static_cast<int>(h.target_cpu);
        }
        replay_sig.assign(h.failure_sig, strnlen(h.failure_sig, sizeof(h.failure_sig)));
        printf("[pctsched] replaying %s: run %u of session 0x%016" PRIx64 ", outcome %s%s%s\n",
               o.replay_path.c_str(), h.run_index, h.session_seed,
               outcome_name(static_cast<Outcome>(h.outcome)), replay_sig.empty() ? "" : ": ",
               replay_sig.c_str());
    }

    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    // Target CPU set: --cpu-list, else the last --cpus CPUs, else one CPU.
    if (o.cpus.empty()) {
        if (o.nr_cpus > 1) {
            for (long c = ncpu - o.nr_cpus; c < ncpu; c++) o.cpus.push_back(static_cast<int>(c));
        } else {
            o.cpus.push_back(o.cpu >= 0 ? o.cpu : static_cast<int>(ncpu - 1));
        }
    }
    o.cpu = o.cpus[0];
    if (o.cpus.size() > PCT_MAX_CPUS || o.cpus.size() >= static_cast<size_t>(ncpu)) {
        fprintf(stderr, "error: %zu target CPUs: at most %d, and fewer than the %ld online\n",
                o.cpus.size(), PCT_MAX_CPUS, ncpu);
        return 2;
    }
    for (int c : o.cpus) {
        if (c < 0 || c >= ncpu) {
            fprintf(stderr, "error: CPU %d but only %ld CPUs online\n", c, ncpu);
            return 2;
        }
    }
    std::string cpu_str;
    for (int c : o.cpus) cpu_str += (cpu_str.empty() ? "" : ",") + std::to_string(c);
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

    std::string exe = find_exe(o.cmd[0]);
    if (exe.empty()) {
        fprintf(stderr, "error: cannot find program '%s'\n", o.cmd[0]);
        return 1;
    }
    bool pmu_ok = true;
    for (int c : o.cpus) pmu_ok = pmu_ok && pmu_available(c);
    if (o.depth && o.instr_period && !pmu_ok) {
        fprintf(stderr, "[pctsched] warning: no hardware instruction counter on CPU %d; "
                        "using timer steps instead\n", o.cpu);
        o.instr_period = 0;
    }
    o.preempt_us = o.preempt_opt >= 0 ? static_cast<unsigned>(o.preempt_opt) : o.instr_period ? 0 : 20;
    Symbolizer sym;
    sym.add_program(exe);

    libbpf_set_print(libbpf_print);
    Scheduler sched;
    SchedulerConfig sc;
    sc.obj_path = o.obj_path;
    sc.target_cpu = o.cpu;
    sc.cpus = o.cpus;
    sc.slice_ns = uint64_t{o.slice_us} * 1000;
    sc.ringbuf_mb = o.ringbuf_mb;
    sc.depth = o.depth;
    sc.preempt_ns = o.depth ? uint64_t{o.preempt_us} * 1000 : 0;
    sc.starve_ns = uint64_t{o.starve_ms} * 1'000'000;
    sc.instr_period = o.depth ? o.instr_period : 0;
    sc.instr_per_thread = !o.instr_per_cpu;
    if (!sched.load(sc) || !sched.attach()) return 1;
    printf("[pctsched] attached: cpu=%s depth=%u preempt=%uus instr-period=%" PRIu64
           " starve=%ums slice=%uus seed=0x%016" PRIx64 " runs=%u timeout=%.1fs aslr=%s\n",
           cpu_str.c_str(), o.depth, o.depth ? o.preempt_us : 0, sc.instr_period, o.starve_ms, o.slice_us,
           o.seed, o.runs,
           o.timeout_s, o.keep_aslr ? "on" : "off");

    signal(SIGINT, SIG_IGN);  // Ctrl-C hits the target; we still detach cleanly

    LaunchOptions lo;
    lo.argv = o.cmd;
    lo.cpu = o.cpu;
    lo.cpus = o.cpus;
    lo.timeout_s = o.timeout_s;
    lo.keep_aslr = o.keep_aslr;
    lo.allow_core = o.allow_core;
    lo.quiesce_s = o.quiesce_ms / 1000.0;
    lo.capture = !o.core_dir.empty();
    if (lo.capture && mkdir(o.core_dir.c_str(), 0755) && errno != EEXIST) {
        fprintf(stderr, "error: mkdir %s: %s\n", o.core_dir.c_str(), strerror(errno));
        return 1;
    }
    std::string exe_base = exe.substr(exe.rfind('/') + 1);
    Session S{o, sched, sc, join_command(o.cmd), lo, sym, exe, exe_base};

    // ---- calibration: estimate k, the number of steps in a run ----
    // k is how many steps the change points are drawn from: a quantile of
    // recent runs' step counts (--k-quantile). The largest (default) leaves
    // change points past the end of short runs; the median fires more of them
    // but never places one late in long runs. Neither won consistently in
    // eval/results/phase4.md.
    bool auto_k = o.depth >= 2 && o.k == 0;
    uint64_t k = o.k;
    std::vector<uint64_t> step_hist;
    auto push_steps = [&](uint64_t n) {
        step_hist.push_back(n);
        if (step_hist.size() > 200) step_hist.erase(step_hist.begin());
        k = std::max<uint64_t>(1, quantile(step_hist, o.k_quantile));
    };
    // Calibration and reproduction runs are measurements: no ptrace capture,
    // no core files.
    auto set_capture = [&](bool on) {
        S.lo.capture = on && !o.core_dir.empty();
        S.want_core = on;
    };
    if (auto_k) {
        set_capture(false);
        unsigned calib_fail = 0;
        for (unsigned i = 0; i < std::max(1u, o.calib_runs); i++) {
            RunRecord rec;
            uint64_t cs = splitmix64(o.seed ^ 0xCA11B000ULL ^ i);
            if (!do_run(S, make_run_ctl(cs, 1, 0), rec)) return 1;  // no change points
            push_steps(rec.stats.nr_steps);
            if (rec.result.outcome != Outcome::Ok) calib_fail++;
        }
        printf("[pctsched] calibrated k=%" PRIu64 " steps (quantile %.2f of %u runs; %u failed "
               "without change points)\n",
               k, o.k_quantile, std::max(1u, o.calib_runs), calib_fail);
        set_capture(true);
    }

    unsigned counts[5] = {};
    std::map<std::string, Bucket> buckets;
    struct Sample {
        unsigned run;
        uint64_t seed, k;
        pct_run_ctl ctl;
        std::string signature;  // empty = passed
    };
    std::vector<Sample> fail_samples, pass_samples;
    unsigned replay_matches = 0;
    unsigned early_hangs = 0;
    long first_failure = -1;
    uint64_t tot_switches = 0, tot_threads = 0, tot_events = 0, tot_steps = 0, tot_hits = 0;
    uint64_t tot_aged = 0;
    uint64_t tot_starved = 0, tot_wakeup_preempts = 0, tot_timer_steps = 0;
    uint64_t tot_kept_prev = 0, tot_serial = 0, tot_create_steps = 0;
    uint64_t tot_instr_steps = 0, tot_instr_ignored = 0, tot_parallel = 0, tot_runs = 0;
    uint64_t wrong_cpu = 0, no_ctx = 0, dropped = 0, lost = 0;
    unsigned traces_saved = 0, done = 0;
    std::string outcome_chars;  // one per run: . ok, C crash, H hang, E error, S setup failed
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
        outcome_chars += ".CHES"[static_cast<int>(r.outcome)];
        bool failed = r.outcome != Outcome::Ok;
        if (failed && first_failure < 0) {
            first_failure = run;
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
        tot_aged += st.nr_aged;
        tot_wakeup_preempts += st.nr_wakeup_preempts;
        tot_kept_prev += st.nr_kept_prev;
        tot_parallel += st.nr_parallel;
        tot_runs += st.nr_runs;
        tot_serial += st.nr_serial_points;
        tot_create_steps += st.nr_create_steps;
        tot_instr_steps += st.nr_instr_steps;
        tot_instr_ignored += st.nr_instr_ignored;
        wrong_cpu += st.nr_wrong_cpu;
        no_ctx += st.nr_no_ctx;
        dropped += st.nr_dropped;
        lost += run_lost;

        Bucket *bucket = nullptr;
        bool new_bucket = false;
        if (failed && r.outcome != Outcome::SetupFailed) {
            const Failure &f = rec.failure;
            if (r.quiesced) early_hangs++;
            auto [it, inserted] = buckets.try_emplace(f.signature);
            bucket = &it->second;
            if (inserted) {
                new_bucket = true;
                bucket->id = buckets.size();
                bucket->signature = f.signature;
                bucket->detail = f.detail;
                bucket->first_run = run;
                bucket->seed = run_seed;
                bucket->k = k;
                bucket->ctl = ctl;
            }
            bucket->count++;
        }

        if (o.runs == 1 || o.verbose || failed) {
            printf("[run %u] %s", run, outcome_name(r.outcome));
            if (r.outcome == Outcome::Crash) printf(" (%s)", strsignal(r.code));
            if (r.outcome == Outcome::Error) printf(" (exit %d)", r.code);
            if (r.outcome == Outcome::Hang && rec.hang)
                printf(" (%s%s)", hang_kind_name(rec.hang->kind), r.quiesced ? ", early" : "");
            printf("  seed=0x%016" PRIx64 " k=%" PRIu64 " cps=%s steps=%llu hits=%llu "
                   "threads=%llu switches=%llu starved=%llu\n",
                   run_seed, k, cps_string(ctl).c_str(), (unsigned long long)st.nr_steps,
                   (unsigned long long)st.nr_change_points_hit, (unsigned long long)st.nr_threads,
                   (unsigned long long)st.nr_switches, (unsigned long long)st.nr_starved);
            if (!rec.core_path.empty()) {
                printf("  core: %s\n    open with: gdb %s %s\n", rec.core_path.c_str(), exe.c_str(),
                       rec.core_path.c_str());
                if (rec.crash.valid)
                    printf("    the crashed thread is LWP %d: in gdb, 'info threads' then "
                           "'thread <Id of LWP %d>'\n",
                           static_cast<int>(rec.crash.tid), static_cast<int>(rec.crash.tid));
            }
            if (bucket) printf("  bug #%u%s: %s\n", bucket->id, new_bucket ? " (new)" : "",
                               bucket->signature.c_str());
            if (new_bucket && !bucket->detail.empty()) fputs(bucket->detail.c_str(), stdout);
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
            h.nr_cpus = static_cast<uint32_t>(o.cpus.size());
            for (size_t i = 0; i < o.cpus.size() && i < PCT_MAX_CPUS; i++) h.cpus[i] = o.cpus[i];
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
            h.instr_per_thread = sc.instr_per_thread ? 1 : 0;
            if (bucket) snprintf(h.failure_sig, sizeof(h.failure_sig), "%s", bucket->signature.c_str());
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

        if (auto_k) push_steps(st.nr_steps);
        if (r.outcome != Outcome::SetupFailed) {
            auto &v = failed ? fail_samples : pass_samples;
            if (v.size() < o.reproduce_max) v.push_back({run, run_seed, k, ctl, rec.failure.signature});
        }
        if (!replay_sig.empty() && rec.failure.signature == replay_sig) replay_matches++;
        if (r.outcome == Outcome::SetupFailed) break;
        if (failed && o.stop_on_failure) break;
    }

    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    // ---- reproduction: rerun sampled seeds with identical inputs ----
    struct ReproResult {
        unsigned same = 0, other_failure = 0, passed = 0, total = 0;
    };
    ReproResult repro_fail, repro_pass;
    if (o.reproduce && !S.ejected) {
        set_capture(false);
        printf("\n[pctsched] reproduction: %zu failing and %zu passing seeds, %u reruns each\n",
               fail_samples.size(), pass_samples.size(), o.reproduce);
        for (auto *group : {&fail_samples, &pass_samples}) {
            for (const Sample &smp : *group) {
                unsigned same = 0, other = 0, ok = 0;
                for (unsigned i = 0; i < o.reproduce; i++) {
                    RunRecord rec;
                    if (!do_run(S, smp.ctl, rec)) break;
                    if (rec.result.outcome == Outcome::Ok) ok++;
                    else if (rec.failure.signature == smp.signature) same++;
                    else other++;
                }
                ReproResult &rr = group == &fail_samples ? repro_fail : repro_pass;
                // For a passing seed, "same" means it passed again.
                unsigned agree = group == &fail_samples ? same : ok;
                rr.same += agree;
                rr.other_failure += group == &fail_samples ? other : other + same;
                rr.passed += group == &fail_samples ? ok : 0;
                rr.total += same + other + ok;
                printf("  run %-5u seed 0x%016" PRIx64 " %-6s %2u/%u same%s%s\n", smp.run, smp.seed,
                       smp.signature.empty() ? "passed" : "failed", agree, same + other + ok,
                       smp.signature.empty() ? "" : "  ", smp.signature.c_str());
            }
        }
        auto pct_ = [](unsigned a, unsigned b) { return b ? 100.0 * a / b : 0.0; };
        printf("[pctsched] reproduction: failing seeds fail the same way %u/%u (%.1f%%), "
               "fail differently %u, pass %u; passing seeds pass again %u/%u (%.1f%%)\n",
               repro_fail.same, repro_fail.total, pct_(repro_fail.same, repro_fail.total),
               repro_fail.other_failure, repro_fail.passed, repro_pass.same, repro_pass.total,
               pct_(repro_pass.same, repro_pass.total));
    }
    if (!replay_sig.empty())
        printf("[pctsched] replay: %u/%u runs reproduced \"%s\"\n", replay_matches, done,
               replay_sig.c_str());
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
        printf("[pctsched] totals: starvation demotions %" PRIu64 " (%" PRIu64
               " for a waiter that aged), wakeup preemptions %" PRIu64
               ", runner kept at slice end %" PRIu64 "\n",
               tot_starved, tot_aged, tot_wakeup_preempts, tot_kept_prev);
        if (o.cpus.size() > 1)
            printf("[pctsched] per run: %.1f of %.1f thread starts overlapped another target CPU\n",
                   double(tot_parallel) / done, double(tot_runs) / done);
    }
    if (!buckets.empty()) {
        std::vector<const Bucket *> bs;
        for (auto &[sig, b] : buckets) bs.push_back(&b);
        std::sort(bs.begin(), bs.end(), [](const Bucket *a, const Bucket *b) {
            return a->count != b->count ? a->count > b->count : a->id < b->id;
        });
        printf("[pctsched] distinct failures: %zu (hangs detected early: %u)\n", bs.size(),
               early_hangs);
        for (const Bucket *b : bs) {
            printf("  bug #%u  %ux  first at run %u: %s\n", b->id, b->count, b->first_run,
                   b->signature.c_str());
            printf("    rerun: pctsched --depth %u --k %" PRIu64 " --run-seed 0x%016" PRIx64
                   " --instr-period %" PRIu64 " --preempt-us %u -- %s\n",
                   o.depth, b->k, b->seed, sc.instr_period, o.preempt_us, S.command.c_str());
        }
        printf("  (reruns replay the same priorities and change points; steps are counted\n"
               "   from hardware or timer events, so a rerun is likely, not certain, to fail\n"
               "   the same way)\n");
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

    if (!o.json_path.empty()) {
        if (FILE *j = fopen(o.json_path.c_str(), "w")) {
            fprintf(j, "{\n  \"command\": \"%s\",\n  \"depth\": %u,\n  \"instr_period\": %" PRIu64
                       ",\n  \"preempt_us\": %u,\n  \"k_quantile\": %g,\n  \"session_seed\": %" PRIu64
                       ",\n  \"runs\": %u,\n  \"seconds\": %.3f,\n  \"ok\": %u, \"crash\": %u, "
                       "\"hang\": %u, \"error\": %u, \"setup_failed\": %u,\n"
                       "  \"first_failure\": %ld,\n  \"hit_rate\": %.4f,\n"
                       "  \"instr_per_thread\": %d,\n  \"nr_cpus\": %zu,\n"
                       "  \"reproduce\": {\"reruns\": %u, \"fail_same\": %u, \"fail_total\": %u, "
                       "\"fail_other\": %u, \"fail_passed\": %u, \"pass_same\": %u, \"pass_total\": %u},\n"
                       "  \"buckets\": [",
                    json_escape(S.command).c_str(), o.depth, sc.instr_period, o.preempt_us,
                    o.k_quantile, o.seed, done, secs, counts[0], counts[1], counts[2], counts[3],
                    counts[4], first_failure, done ? double(tot_hits) / done : 0.0,
                    sc.instr_per_thread ? 1 : 0, o.cpus.size(), o.reproduce, repro_fail.same, repro_fail.total,
                    repro_fail.other_failure, repro_fail.passed, repro_pass.same, repro_pass.total);
            bool first = true;
            for (auto &[sig, b] : buckets) {
                fprintf(j, "%s\n    {\"id\": %u, \"count\": %u, \"first_run\": %u, \"seed\": %" PRIu64
                           ", \"k\": %" PRIu64 ", \"signature\": \"%s\"}",
                        first ? "" : ",", b.id, b.count, b.first_run, b.seed, b.k,
                        json_escape(sig).c_str());
                first = false;
            }
            fprintf(j, "\n  ],\n  \"outcomes\": \"%s\"\n}\n", outcome_chars.c_str());
            fclose(j);
        } else {
            fprintf(stderr, "error: writing %s: %s\n", o.json_path.c_str(), strerror(errno));
        }
    }

    bool ok = !S.ejected && wrong_cpu == 0 && no_ctx == 0 && counts[4] == 0;
    printf("[pctsched] %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
