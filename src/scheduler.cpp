#include "scheduler.hpp"

#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace pct {

namespace {
bool ends_with(std::string_view s, std::string_view suf) {
    return s.size() >= suf.size() && s.substr(s.size() - suf.size()) == suf;
}
}  // namespace

Scheduler::~Scheduler() {
    detach();
    if (rb_) ring_buffer__free(rb_);
    if (obj_) bpf_object__close(obj_);
}

bool Scheduler::load(const SchedulerConfig &c) {
    obj_ = bpf_object__open_file(c.obj_path.c_str(), nullptr);
    if (!obj_) {
        fprintf(stderr, "error: open %s: %s\n", c.obj_path.c_str(), strerror(errno));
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
    events_map_ = bpf_object__find_map_by_name(obj_, "events");
    crash_ = bpf_object__find_map_by_name(obj_, "crash");
    if (!bss_ || !rodata_ || !ops_ || !thread_info_ || !events_map_ || !crash_) {
        fprintf(stderr, "error: BPF object is missing an expected map\n");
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
    cpus_ = c.cpus.empty() ? std::vector<int>{c.target_cpu} : c.cpus;
    if (cpus_.size() > PCT_MAX_CPUS) {
        fprintf(stderr, "error: at most %d target CPUs\n", PCT_MAX_CPUS);
        return false;
    }
    pct_config cfg{};
    cfg.target_cpu = static_cast<u32>(cpus_[0]);
    cfg.nr_cpus = static_cast<u32>(cpus_.size());
    for (size_t i = 0; i < cpus_.size(); i++) cfg.cpus[i] = static_cast<u32>(cpus_[i]);
    cfg.slice_ns = c.slice_ns;
    cfg.depth = c.depth;
    cfg.preempt_ns = c.preempt_ns;
    cfg.starve_ns = c.starve_ns;
    instr_period_ = c.instr_period;
    instr_per_thread_ = c.instr_per_thread;
    memcpy(ro.data(), &cfg, sizeof(cfg));
    if (int err = bpf_map__set_initial_value(rodata_, ro.data(), ro.size())) {
        fprintf(stderr, "error: set .rodata: %s\n", strerror(-err));
        return false;
    }
    if (int err = bpf_map__set_max_entries(events_map_, c.ringbuf_mb * 1024u * 1024u)) {
        fprintf(stderr, "error: ring buffer size: %s\n", strerror(-err));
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
    rb_ = ring_buffer__new(bpf_map__fd(events_map_), &Scheduler::on_event, this, nullptr);
    if (!rb_) {
        fprintf(stderr, "error: ring_buffer__new: %s\n", strerror(errno));
        return false;
    }
    // Events emitted from the instruction-counter NMI (see pct.bpf.c).
    bpf_map *nmi = bpf_object__find_map_by_name(obj_, "nmi_events");
    if (!nmi || ring_buffer__add(rb_, bpf_map__fd(nmi), &Scheduler::on_event, this)) {
        fprintf(stderr, "error: nmi_events ring: %s\n", strerror(errno));
        return false;
    }
    return true;
}

bool Scheduler::attach() {
    // Tracepoints first, so no futex event of the first run is missed.
    for (const char *name : {"on_sys_enter", "on_sys_exit", "on_signal_deliver"}) {
        bpf_program *prog = bpf_object__find_program_by_name(obj_, name);
        bpf_link *l = prog ? bpf_program__attach(prog) : nullptr;
        if (!l) {
            fprintf(stderr, "error: attach %s: %s\n", name, strerror(errno));
            return false;
        }
        tp_links_.push_back(l);
    }
    ops_link_ = bpf_map__attach_struct_ops(ops_);
    if (!ops_link_) {
        fprintf(stderr, "error: attach struct_ops: %s\n", strerror(errno));
        return false;
    }
    if (instr_period_ && !instr_per_thread_) {
        // One counter per target CPU, user-mode instructions only; the BPF
        // program ignores overflows that hit non-target tasks.
        bpf_program *prog = bpf_object__find_program_by_name(obj_, "on_instr_overflow");
        for (int cpu : cpus_) {
            perf_event_attr a{};
            a.size = sizeof(a);
            a.type = PERF_TYPE_HARDWARE;
            a.config = PERF_COUNT_HW_INSTRUCTIONS;
            a.sample_period = instr_period_;
            a.exclude_kernel = 1;
            a.exclude_hv = 1;
            a.disabled = 1;
            int fd = static_cast<int>(
                syscall(SYS_perf_event_open, &a, -1, cpu, -1, PERF_FLAG_FD_CLOEXEC));
            if (fd < 0) {
                fprintf(stderr, "error: perf_event_open(instructions, cpu %d): %s\n", cpu,
                        strerror(errno));
                return false;
            }
            instr_fds_.push_back(fd);
            bpf_link *l = prog ? bpf_program__attach_perf_event(prog, fd) : nullptr;
            if (!l) {
                fprintf(stderr, "error: attach on_instr_overflow (cpu %d): %s\n", cpu,
                        strerror(errno));
                return false;
            }
            instr_links_.push_back(l);
            ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);
        }
    }
    return true;
}

bool Scheduler::begin_target(pid_t pid) {
    if (!instr_period_ || !instr_per_thread_) return true;
    end_target();
    perf_event_attr a{};
    a.size = sizeof(a);
    a.type = PERF_TYPE_HARDWARE;
    a.config = PERF_COUNT_HW_INSTRUCTIONS;
    a.sample_period = instr_period_;
    a.exclude_kernel = 1;
    a.exclude_hv = 1;
    a.disabled = 1;
    a.enable_on_exec = 1;  // count the target program, not the launcher's pre-exec code
    a.inherit = 1;         // every thread it creates gets its own counter + this program
    thread_fd_ = static_cast<int>(syscall(SYS_perf_event_open, &a, pid, -1, -1, PERF_FLAG_FD_CLOEXEC));
    if (thread_fd_ < 0) {
        fprintf(stderr, "error: perf_event_open(instructions, pid %d): %s\n", pid, strerror(errno));
        return false;
    }
    bpf_program *prog = bpf_object__find_program_by_name(obj_, "on_instr_overflow");
    thread_link_ = prog ? bpf_program__attach_perf_event(prog, thread_fd_) : nullptr;
    if (!thread_link_) {
        fprintf(stderr, "error: attach on_instr_overflow to pid %d: %s\n", pid, strerror(errno));
        end_target();
        return false;
    }
    return true;
}

void Scheduler::end_target() {
    if (thread_link_) {
        bpf_link__destroy(thread_link_);
        thread_link_ = nullptr;
    }
    if (thread_fd_ >= 0) {
        close(thread_fd_);
        thread_fd_ = -1;
    }
}

void Scheduler::detach() {
    end_target();
    for (bpf_link *l : instr_links_) bpf_link__destroy(l);
    instr_links_.clear();
    for (int fd : instr_fds_) close(fd);
    instr_fds_.clear();
    if (ops_link_) {
        bpf_link__destroy(ops_link_);
        ops_link_ = nullptr;
    }
    for (bpf_link *l : tp_links_) bpf_link__destroy(l);
    tp_links_.clear();
}

// Map lookup syscall: libbpf 1.3 does not remap .bss without a skeleton.
const pct_stats *Scheduler::stats() {
    const u32 key = 0;
    if (bpf_map__lookup_elem(bss_, &key, sizeof(key), bss_buf_.data(), bss_buf_.size(), 0))
        return nullptr;
    return reinterpret_cast<const pct_stats *>(bss_buf_.data());
}

std::vector<pct_thread_info> Scheduler::threads(uint64_t n) {
    std::vector<pct_thread_info> out;
    for (u32 i = 0; i < n && i < PCT_MAX_THREADS; i++) {
        pct_thread_info ti{};
        if (bpf_map__lookup_elem(thread_info_, &i, sizeof(i), &ti, sizeof(ti), 0) == 0)
            out.push_back(ti);
    }
    return out;
}

bool Scheduler::reset(uint64_t nr_threads, const pct_run_ctl &ctl) {
    std::vector<char> zero(bss_buf_.size(), 0);
    reinterpret_cast<pct_stats *>(zero.data())->ctl = ctl;
    const u32 key = 0;
    if (bpf_map__update_elem(bss_, &key, sizeof(key), zero.data(), zero.size(), 0)) return false;
    pct_thread_info ti{};
    for (u32 i = 0; i < nr_threads && i < PCT_MAX_THREADS; i++)
        bpf_map__update_elem(thread_info_, &i, sizeof(i), &ti, sizeof(ti), 0);
    pct_crash c{};
    if (bpf_map__update_elem(crash_, &key, sizeof(key), &c, sizeof(c), 0)) return false;
    events_.clear();
    return true;
}

bool Scheduler::crash(pct_crash &out) {
    const u32 key = 0;
    return bpf_map__lookup_elem(crash_, &key, sizeof(key), &out, sizeof(out), 0) == 0;
}

int Scheduler::on_event(void *ctx, void *data, size_t size) {
    if (size < sizeof(pct_event)) return 0;
    auto *self = static_cast<Scheduler *>(ctx);
    pct_event e;
    memcpy(&e, data, sizeof(e));
    self->events_.push_back(e);
    return 0;
}

int Scheduler::drain() { return ring_buffer__consume(rb_); }

std::vector<pct_event> Scheduler::take_events() {
    std::vector<pct_event> out;
    out.swap(events_);
    // Two rings: restore the global order.
    std::sort(out.begin(), out.end(),
              [](const pct_event &a, const pct_event &b) { return a.seq < b.seq; });
    return out;
}

}  // namespace pct
