// pctsched, Phase 1: run a program pinned to one CPU under the pctsched
// sched_ext scheduler, once or many times, and report per-thread scheduling
// stats and outcomes.
//
//   sudo ./build/pctsched --cpu 11 -- ./build/bench/lost_update
//   sudo ./build/pctsched --cpu 11 --runs 500 --timeout 2 -- ./build/bench/toctou
//
// The scheduler is loaded once and stays attached across runs; per-run stats
// are reset between runs. Plain libbpf object APIs, no skeleton: see
// smoke_main.cpp for why.

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/personality.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include "../bpf/pct_shared.h"
}

#ifndef SCHED_EXT
#define SCHED_EXT 7
#endif
#ifndef PCT_BPF_OBJ
#define PCT_BPF_OBJ "pct.bpf.o"
#endif

namespace {

struct Options {
    const char *obj_path = PCT_BPF_OBJ;
    int cpu = -1;  // default: last online CPU
    unsigned slice_us = 5000;
    unsigned runs = 1;
    double timeout_s = 5.0;
    bool keep_aslr = false;
    bool verbose = false;
    char **cmd = nullptr;
};

enum class Outcome { Ok, Crash, Hang, Error, SetupFailed };

const char *outcome_name(Outcome o) {
    switch (o) {
    case Outcome::Ok: return "ok";
    case Outcome::Crash: return "crash";
    case Outcome::Hang: return "hang";
    case Outcome::Error: return "error";
    case Outcome::SetupFailed: return "setup-failed";
    }
    return "?";
}

struct RunResult {
    Outcome outcome = Outcome::Ok;
    int code = 0;  // exit code or signal number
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
            "  --cpu N         CPU to pin the target to (default: last online CPU)\n"
            "  --slice-us N    time slice per dispatch in microseconds (default 5000)\n"
            "  --runs N        run the command N times (default 1)\n"
            "  --timeout S     seconds before a run counts as a hang (default 5)\n"
            "  --keep-aslr     do not disable address-space randomisation\n"
            "  --verbose       print the thread table for every run\n"
            "  --obj PATH      BPF object (default: build dir pct.bpf.o)\n",
            prog);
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

// ---------------------------------------------------------------------------
// BPF object handling

class Scheduler {
public:
    ~Scheduler() {
        detach();
        if (obj_) bpf_object__close(obj_);
    }

    bool load(const Options &o) {
        obj_ = bpf_object__open_file(o.obj_path, nullptr);
        if (!obj_) {
            fprintf(stderr, "error: open %s: %s\n", o.obj_path, strerror(errno));
            return false;
        }
        bpf_map *map;
        bpf_object__for_each_map(map, obj_) {
            std::string_view name = bpf_map__name(map);
            if (ends_with(name, ".bss")) bss_ = map;
            if (ends_with(name, ".rodata")) rodata_ = map;
        }
        ops_ = bpf_object__find_map_by_name(obj_, "pct_ops");
        thread_info_ = bpf_object__find_map_by_name(obj_, "thread_info");
        if (!bss_ || !rodata_ || !ops_ || !thread_info_) {
            fprintf(stderr, "error: BPF object is missing .bss/.rodata/pct_ops/thread_info\n");
            return false;
        }

        // `cfg` is the only .rodata variable; patch it before load.
        size_t ro_size = 0;
        const void *ro_init = bpf_map__initial_value(rodata_, &ro_size);
        if (!ro_init || ro_size < sizeof(pct_config)) {
            fprintf(stderr, "error: unexpected .rodata size %zu\n", ro_size);
            return false;
        }
        std::vector<char> ro(static_cast<const char *>(ro_init),
                             static_cast<const char *>(ro_init) + ro_size);
        pct_config cfg{};
        cfg.target_cpu = static_cast<u32>(o.cpu);
        cfg.slice_ns = static_cast<u64>(o.slice_us) * 1000;
        memcpy(ro.data(), &cfg, sizeof(cfg));
        if (int err = bpf_map__set_initial_value(rodata_, ro.data(), ro.size())) {
            fprintf(stderr, "error: set .rodata: %s\n", strerror(-err));
            return false;
        }

        if (int err = bpf_object__load(obj_)) {
            fprintf(stderr, "error: load (verifier/BTF): %s\n", strerror(-err));
            return false;
        }
        bss_buf_.resize(bpf_map__value_size(bss_));
        if (bss_buf_.size() < sizeof(pct_stats)) {
            fprintf(stderr, "error: .bss smaller than pct_stats\n");
            return false;
        }
        return true;
    }

    bool attach() {
        link_ = bpf_map__attach_struct_ops(ops_);
        if (!link_) {
            fprintf(stderr, "error: attach struct_ops: %s\n", strerror(errno));
            return false;
        }
        return true;
    }

    void detach() {
        if (link_) {
            bpf_link__destroy(link_);
            link_ = nullptr;
        }
    }

    // Map lookup syscall: libbpf 1.3 does not remap .bss without a skeleton.
    const pct_stats *stats() {
        const u32 key = 0;
        if (bpf_map__lookup_elem(bss_, &key, sizeof(key), bss_buf_.data(), bss_buf_.size(), 0))
            return nullptr;
        return reinterpret_cast<const pct_stats *>(bss_buf_.data());
    }

    std::vector<pct_thread_info> threads(u64 n) {
        std::vector<pct_thread_info> out;
        for (u32 i = 0; i < n && i < PCT_MAX_THREADS; i++) {
            pct_thread_info ti{};
            if (bpf_map__lookup_elem(thread_info_, &i, sizeof(i), &ti, sizeof(ti), 0) == 0)
                out.push_back(ti);
        }
        return out;
    }

    // Zero per-run state. Only safe when no target task is alive.
    bool reset(u64 nr_threads) {
        std::vector<char> zero(bss_buf_.size(), 0);
        const u32 key = 0;
        if (bpf_map__update_elem(bss_, &key, sizeof(key), zero.data(), zero.size(), 0))
            return false;
        pct_thread_info ti{};
        for (u32 i = 0; i < nr_threads && i < PCT_MAX_THREADS; i++)
            bpf_map__update_elem(thread_info_, &i, sizeof(i), &ti, sizeof(ti), 0);
        return true;
    }

private:
    static bool ends_with(std::string_view s, std::string_view suf) {
        return s.size() >= suf.size() && s.substr(s.size() - suf.size()) == suf;
    }

    bpf_object *obj_ = nullptr;
    bpf_map *bss_ = nullptr, *rodata_ = nullptr, *ops_ = nullptr, *thread_info_ = nullptr;
    bpf_link *link_ = nullptr;
    std::vector<char> bss_buf_;
};

// ---------------------------------------------------------------------------
// Launching the target

// glibc's <sys/pidfd.h> lacks extern "C" guards, so call the syscall directly.
int pidfd_open_(pid_t pid) { return static_cast<int>(syscall(SYS_pidfd_open, pid, 0)); }

// Child side: pin, disable ASLR, switch to SCHED_EXT, exec. Setup errors are
// reported through `errfd` (close-on-exec, so a successful exec sends nothing).
[[noreturn]] void child_exec(const Options &o, int errfd) {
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
    sched_param sp{};
    if (sched_setscheduler(0, SCHED_EXT, &sp)) fail("sched_setscheduler(SCHED_EXT)");
    execvp(o.cmd[0], o.cmd);
    fail("exec");
    __builtin_unreachable();
}

RunResult run_once(const Options &o) {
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
        return {Outcome::SetupFailed, 0};
    }

    // Exec succeeded: wait with a timeout via pidfd.
    int pfd = pidfd_open_(pid);
    bool hung = false;
    if (pfd >= 0) {
        pollfd p{pfd, POLLIN, 0};
        int ms = static_cast<int>(o.timeout_s * 1000);
        int r;
        while ((r = poll(&p, 1, ms)) < 0 && errno == EINTR) {
        }
        hung = (r == 0);
        close(pfd);
    }
    if (hung) kill(-pid, SIGKILL);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    kill(-pid, SIGKILL);  // reap anything the target left behind in its group

    if (hung) return {Outcome::Hang, 0};
    if (WIFSIGNALED(status)) return {Outcome::Crash, WTERMSIG(status)};
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0) return {Outcome::Error, WEXITSTATUS(status)};
    return {Outcome::Ok, 0};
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
    if (!parse_args(argc, argv, o) || o.runs == 0) {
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

    libbpf_set_print(libbpf_print);
    Scheduler sched;
    if (!sched.load(o) || !sched.attach()) return 1;
    printf("[pctsched] attached: cpu=%d slice=%uus runs=%u timeout=%.1fs aslr=%s\n", o.cpu,
           o.slice_us, o.runs, o.timeout_s, o.keep_aslr ? "on" : "off");

    signal(SIGINT, SIG_IGN);  // Ctrl-C hits the target; we still detach cleanly

    unsigned counts[5] = {};
    long first_failure = -1;
    u64 total_switches = 0, total_threads = 0, wrong_cpu = 0, no_ctx = 0;
    bool ejected = false;
    auto t0 = std::chrono::steady_clock::now();

    for (unsigned run = 1; run <= o.runs; run++) {
        RunResult r = run_once(o);
        counts[static_cast<int>(r.outcome)]++;
        if (r.outcome != Outcome::Ok && first_failure < 0) first_failure = run;

        const pct_stats *s = sched.stats();
        if (!s) {
            fprintf(stderr, "error: reading stats: %s\n", strerror(errno));
            break;
        }
        total_switches += s->nr_switches;
        total_threads += s->nr_threads;
        wrong_cpu += s->nr_wrong_cpu;
        no_ctx += s->nr_no_ctx;

        if (o.runs == 1 || o.verbose || r.outcome != Outcome::Ok) {
            printf("[run %u] %s", run, outcome_name(r.outcome));
            if (r.outcome == Outcome::Crash) printf(" (%s)", strsignal(r.code));
            if (r.outcome == Outcome::Error) printf(" (exit %d)", r.code);
            printf("  threads=%llu runs=%llu switches=%llu wrong_cpu=%llu\n",
                   (unsigned long long)s->nr_threads, (unsigned long long)s->nr_runs,
                   (unsigned long long)s->nr_switches, (unsigned long long)s->nr_wrong_cpu);
            if (o.runs == 1 || o.verbose) print_thread_table(sched.threads(s->nr_threads));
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
        printf("[pctsched] avg threads/run %.1f, avg thread switches/run %.1f\n",
               double(total_threads) / done, double(total_switches) / done);
    }
    printf("[pctsched] invariants: wrong_cpu=%llu no_ctx=%llu (both must be 0)\n",
           (unsigned long long)wrong_cpu, (unsigned long long)no_ctx);
    if (s && !ejected)
        printf("[pctsched] detached: %s, state now %s\n", exit_kind_name(s->exit.kind),
               read_scx_state().c_str());

    bool ok = !ejected && wrong_cpu == 0 && no_ctx == 0 && counts[4] == 0;
    printf("[pctsched] %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
