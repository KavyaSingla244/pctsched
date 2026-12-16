// Wrapper around the pct.bpf.o object: configure, load, attach, read stats,
// drain the flight-recorder ring buffer. Plain libbpf object APIs, no
// skeleton (system libbpf 1.3 is too old for bpftool 7.7 skeletons).
#pragma once

#include <bpf/libbpf.h>

#include <cstdint>
#include <string>
#include <vector>

extern "C" {
#include "../bpf/pct_shared.h"
}

namespace pct {

struct SchedulerConfig {
    std::string obj_path;
    int target_cpu = 0;            // == cpus[0]
    std::vector<int> cpus;         // target CPU set (Phase 6); empty = {target_cpu}
    uint64_t slice_ns = 5'000'000;
    unsigned ringbuf_mb = PCT_RINGBUF_DEFAULT_MB;  // power of two
    uint32_t depth = 0;            // 0 = FIFO
    uint64_t preempt_ns = 0;       // mean preemption-timer interval, 0 = off
    uint64_t starve_ns = 20'000'000;
    uint64_t instr_period = 0;     // user instructions per PCT step, 0 = off
    // Count each target thread's own user instructions (a per-process counter
    // inherited by every thread) instead of everything on the target CPU.
    bool instr_per_thread = false;
};

class Scheduler {
public:
    Scheduler() = default;
    Scheduler(const Scheduler &) = delete;
    Scheduler &operator=(const Scheduler &) = delete;
    ~Scheduler();

    bool load(const SchedulerConfig &cfg);
    bool attach();  // struct_ops + futex tracepoints
    void detach();

    // Snapshot of the .bss stats (map lookup syscall). nullptr on error.
    const pct_stats *stats();
    std::vector<pct_thread_info> threads(uint64_t n);
    // Zero per-run counters and install this run's inputs (seeds, change
    // points). Only safe when no target task is alive.
    bool reset(uint64_t nr_threads, const pct_run_ctl &ctl);

    // Per-thread instruction counting: open the counter on a freshly forked
    // target before it execs (it starts counting at exec and is inherited by
    // every thread it creates), and close it after the run.
    bool begin_target(pid_t pid);
    void end_target();

    // The first fatal signal of the current run (valid == 0 if none).
    bool crash(pct_crash &out);

    // Move everything currently in the ring buffer into `events_`.
    int drain();
    std::vector<pct_event> take_events();

private:
    static int on_event(void *ctx, void *data, size_t size);

    bpf_object *obj_ = nullptr;
    bpf_map *bss_ = nullptr, *rodata_ = nullptr, *ops_ = nullptr;
    bpf_map *thread_info_ = nullptr, *events_map_ = nullptr, *crash_ = nullptr;
    bpf_link *ops_link_ = nullptr;
    std::vector<bpf_link *> instr_links_;  // CPU-wide counters, one per target CPU
    std::vector<int> instr_fds_;
    std::vector<int> cpus_;
    uint64_t instr_period_ = 0;
    bool instr_per_thread_ = true;
    bpf_link *thread_link_ = nullptr;
    int thread_fd_ = -1;
    std::vector<bpf_link *> tp_links_;
    ring_buffer *rb_ = nullptr;
    std::vector<char> bss_buf_;
    std::vector<pct_event> events_;
};

}  // namespace pct
