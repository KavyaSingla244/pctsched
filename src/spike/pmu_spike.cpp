// PMU feasibility spike (option C): can user-mode instruction counts drive
// PCT steps from BPF, and can such a step preempt the thread?
//
//   sudo ./build/pmu_spike [--cpu N] [--iters N]
//
// For each probe object it reports whether the verifier accepts it and, for
// the ones that load, attaches them to a busy-loop child via a per-thread
// "user instructions retired" counter and measures what happens:
//   count    overflow rate vs. expected, user/kernel mode, where IPs land
//   kick     may a perf_event program call scx_bpf_kick_cpu() (load only)
//   timer    may it start a BPF timer, and does the timer fire from NMI
//   irqwork  fallback: ring-buffer doorbell -> irq_work_entry tracepoint
// Nothing here touches the scheduler; no sched_ext scheduler is loaded.

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <dlfcn.h>
#include <linux/perf_event.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include "../../bpf/spike_shared.h"
}

#ifndef SPIKE_OBJ_DIR
#define SPIKE_OBJ_DIR "."
#endif

namespace {

std::string g_log;
bool g_capture = false;

int libbpf_print(enum libbpf_print_level level, const char *fmt, va_list ap) {
    if (g_capture) {
        char buf[4096];
        vsnprintf(buf, sizeof(buf), fmt, ap);
        g_log += buf;
        return 0;
    }
    if (level == LIBBPF_DEBUG) return 0;
    return vfprintf(stderr, fmt, ap);
}

// ---- workload: a pure-userspace loop in a known function ----

extern "C" __attribute__((noinline)) void spin_loop(long iters) {
    volatile long x = 0;
    for (long i = 0; i < iters; i++) x = x + i;  // a handful of user instructions per iteration
}

// ---- perf ----

int perf_open(pid_t pid, uint64_t period) {
    perf_event_attr a{};
    a.size = sizeof(a);
    a.type = PERF_TYPE_HARDWARE;
    a.config = PERF_COUNT_HW_INSTRUCTIONS;
    a.exclude_kernel = 1;  // count user-mode instructions only
    a.exclude_hv = 1;
    a.disabled = 1;
    if (period) a.sample_period = period;
    return static_cast<int>(syscall(SYS_perf_event_open, &a, pid, -1, -1, PERF_FLAG_FD_CLOEXEC));
}

struct Measurement {
    bool ok = false;
    uint64_t user_instructions = 0;  // from a separate counting event
    double child_ms = 0;
    spike_stats st{};
};

class Probe {
public:
    explicit Probe(std::string name) : name_(std::move(name)) {}
    ~Probe() {
        if (obj_) bpf_object__close(obj_);
    }

    bool load() {
        std::string path = std::string(SPIKE_OBJ_DIR) + "/spike_" + name_ + ".bpf.o";
        obj_ = bpf_object__open_file(path.c_str(), nullptr);
        if (!obj_) {
            error_ = "open " + path + ": " + strerror(errno);
            return false;
        }
        g_log.clear();
        g_capture = true;
        int err = bpf_object__load(obj_);
        g_capture = false;
        if (err) {
            error_ = std::string("load failed: ") + strerror(-err);
            return false;
        }
        bpf_map *m;
        bpf_object__for_each_map(m, obj_) {
            std::string_view n = bpf_map__name(m);
            if (n.size() >= 4 && n.substr(n.size() - 4) == ".bss") bss_ = m;
        }
        prog_ = bpf_object__find_program_by_name(obj_, "on_overflow");
        if (!bss_ || !prog_ || bpf_map__value_size(bss_) < sizeof(spike_stats)) {
            error_ = "object layout unexpected";
            return false;
        }
        // Extra (non-perf) programs such as the irq_work tracepoint attach now.
        bpf_program *p;
        bpf_object__for_each_program(p, obj_) {
            if (p == prog_) continue;
            bpf_link *l = bpf_program__attach(p);
            if (!l) {
                error_ = std::string("attach ") + bpf_program__name(p) + ": " + strerror(errno);
                return false;
            }
            extra_links_.push_back(l);
        }
        return true;
    }

    void detach_extras() {
        for (bpf_link *l : extra_links_) bpf_link__destroy(l);
        extra_links_.clear();
    }

    const std::string &error() const { return error_; }
    const std::string &name() const { return name_; }

    bool reset() {
        std::vector<char> z(bpf_map__value_size(bss_), 0);
        u32 k = 0;
        return bpf_map__update_elem(bss_, &k, sizeof(k), z.data(), z.size(), 0) == 0;
    }
    bool read(spike_stats &out) {
        std::vector<char> b(bpf_map__value_size(bss_));
        u32 k = 0;
        if (bpf_map__lookup_elem(bss_, &k, sizeof(k), b.data(), b.size(), 0)) return false;
        memcpy(&out, b.data(), sizeof(out));
        return true;
    }

    // Run the busy loop in a pinned child with the overflow program attached
    // to its user-instruction counter (period 0 = counting only, no program).
    Measurement measure(int cpu, long iters, uint64_t period) {
        Measurement m;
        if (!reset()) return m;
        int go[2];
        if (pipe(go)) return m;
        pid_t child = fork();
        if (child == 0) {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(cpu, &set);
            sched_setaffinity(0, sizeof(set), &set);
            close(go[1]);
            char c;
            if (::read(go[0], &c, 1) != 1) _exit(1);
            spin_loop(iters);
            _exit(0);
        }
        close(go[0]);
        int cfd = perf_open(child, 0);
        int sfd = period ? perf_open(child, period) : -1;
        bpf_link *link = nullptr;
        if (cfd < 0 || (period && sfd < 0)) {
            fprintf(stderr, "  perf_event_open: %s\n", strerror(errno));
        } else if (period && !(link = bpf_program__attach_perf_event(prog_, sfd))) {
            fprintf(stderr, "  attach perf_event program: %s\n", strerror(errno));
        } else {
            ioctl(cfd, PERF_EVENT_IOC_ENABLE, 0);
            if (sfd >= 0) ioctl(sfd, PERF_EVENT_IOC_ENABLE, 0);
            m.ok = true;
        }
        auto t0 = std::chrono::steady_clock::now();
        if (write(go[1], "g", 1) != 1) m.ok = false;
        close(go[1]);
        waitpid(child, nullptr, 0);
        m.child_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (cfd >= 0) {
            uint64_t v = 0;
            if (::read(cfd, &v, sizeof(v)) == sizeof(v)) m.user_instructions = v;
            close(cfd);
        }
        if (link) bpf_link__destroy(link);
        if (sfd >= 0) close(sfd);
        usleep(20000);  // let a pending timer callback / irq_work run
        read(m.st);
        return m;
    }

    void print_verifier_tail(int lines) const {
        std::vector<std::string> ls;
        size_t pos = 0;
        while (pos < g_log.size()) {
            size_t nl = g_log.find('\n', pos);
            if (nl == std::string::npos) nl = g_log.size();
            if (nl > pos) ls.push_back(g_log.substr(pos, nl - pos));
            pos = nl + 1;
        }
        size_t from = ls.size() > size_t(lines) ? ls.size() - lines : 0;
        for (size_t i = from; i < ls.size(); i++) printf("    | %s\n", ls[i].c_str());
    }

private:
    std::string name_, error_;
    bpf_object *obj_ = nullptr;
    bpf_map *bss_ = nullptr;
    bpf_program *prog_ = nullptr;
    std::vector<bpf_link *> extra_links_;
};

std::string symbolize(uint64_t ip) {
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(ip), &info) && info.dli_sname) {
        char b[160];
        snprintf(b, sizeof(b), "%s+0x%" PRIx64, info.dli_sname,
                 ip - reinterpret_cast<uint64_t>(info.dli_saddr));
        return b;
    }
    char b[32];
    snprintf(b, sizeof(b), "0x%" PRIx64, ip);
    return b;
}

void report_ips(const spike_stats &st) {
    uint64_t n = std::min<uint64_t>(st.nr_ips, SPIKE_NR_IPS);
    if (!n) return;
    std::map<std::string, unsigned> hist;
    unsigned in_loop = 0;
    for (uint64_t i = 0; i < n; i++) {
        std::string s = symbolize(st.ips[i]);
        if (s.rfind("spin_loop+", 0) == 0) in_loop++;
        hist[s]++;
    }
    printf("    sampled IPs: %u/%" PRIu64 " in spin_loop, %zu distinct:", in_loop, n, hist.size());
    std::vector<std::pair<unsigned, std::string>> v;
    for (auto &[k, c] : hist) v.push_back({c, k});
    std::sort(v.rbegin(), v.rend());
    for (size_t i = 0; i < v.size() && i < 8; i++) printf(" %s(%u)", v[i].second.c_str(), v[i].first);
    printf("\n");
}

}  // namespace

int main(int argc, char **argv) {
    int cpu = static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN) - 1);
    long iters = 50'000'000;
    for (int i = 1; i < argc; i++) {
        std::string_view a = argv[i];
        if (a == "--cpu" && i + 1 < argc) cpu = atoi(argv[++i]);
        else if (a == "--iters" && i + 1 < argc) iters = atol(argv[++i]);
        else {
            fprintf(stderr, "usage: %s [--cpu N] [--iters N]\n", argv[0]);
            return 2;
        }
    }
    if (geteuid() != 0) {
        fprintf(stderr, "error: needs root (perf_event_open on another process + BPF)\n");
        return 1;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    libbpf_set_print(libbpf_print);
    printf("[spike] cpu=%d iters=%ld\n", cpu, iters);

    // Baseline: the loop with only a counting event, no overflow program.
    {
        Probe p("count");
        if (p.load()) {
            Measurement b = p.measure(cpu, iters, 0);
            printf("[spike] baseline: %" PRIu64 " user instructions in %.1fms (%.2f instr/iter)\n",
                   b.user_instructions, b.child_ms, double(b.user_instructions) / iters);
        }
    }

    const uint64_t periods_all[] = {1'000'000, 100'000, 10'000, 2'000};
    for (const char *name : {"count", "kick", "timer", "irqwork"}) {
        Probe p(name);
        printf("\n== probe %s\n", name);
        if (!p.load()) {
            printf("  LOAD REJECTED: %s\n", p.error().c_str());
            p.print_verifier_tail(12);
            continue;
        }
        printf("  loaded OK\n");
        std::string_view n = name;
        if (n == "kick") {
            // Without a sched_ext scheduler a kick is a no-op; loading is the question.
            Measurement m = p.measure(cpu, iters / 10, 100'000);
            printf("  ran: overflows=%" PRIu64 " kick_called=%" PRIu64 "\n", m.st.overflows,
                   m.st.kick_called);
            continue;
        }
        for (uint64_t period : periods_all) {
            if (n == "timer" && period < 10'000) continue;
            Measurement m = p.measure(cpu, iters, period);
            if (!m.ok) {
                printf("  period %" PRIu64 ": measurement failed\n", period);
                continue;
            }
            double expected = double(m.user_instructions) / period;
            printf("  period %-8" PRIu64 " overflows %-8" PRIu64 " expected %-10.0f ratio %.3f  "
                   "user %" PRIu64 " kernel %" PRIu64 "  child %.1fms\n",
                   period, m.st.overflows, expected, expected ? m.st.overflows / expected : 0,
                   m.st.user_mode, m.st.kernel_mode, m.child_ms);
            if (n == "count") report_ips(m.st);
            if (n == "timer")
                printf("    timer: init=%" PRId64 " start ok=%" PRIu64 " err=%" PRIu64
                       " (last %" PRId64 ") fired=%" PRIu64 " lat avg %.1fus max %.1fus\n",
                       m.st.timer_init_ret, m.st.timer_start_ok, m.st.timer_start_err,
                       m.st.timer_start_last_err, m.st.timer_fired,
                       m.st.timer_fired ? m.st.timer_lat_sum_ns / 1000.0 / m.st.timer_fired : 0,
                       m.st.timer_lat_max_ns / 1000.0);
            if (n == "irqwork")
                printf("    irq_work: submitted=%" PRIu64 " reserve_failed=%" PRIu64
                       " entries=%" PRIu64 " matched=%" PRIu64 " same_task=%" PRIu64
                       " overwritten=%" PRIu64 " lat avg %.2fus max %.1fus\n",
                       m.st.rb_submitted, m.st.rb_reserve_failed, m.st.irqwork_entries,
                       m.st.irqwork_matched, m.st.irqwork_same_task, m.st.pending_overwritten,
                       m.st.irqwork_matched ? m.st.irqwork_lat_sum_ns / 1000.0 / m.st.irqwork_matched : 0,
                       m.st.irqwork_lat_max_ns / 1000.0);
        }
        p.detach_extras();
    }
    printf("\n[spike] done\n");
    return 0;
}
