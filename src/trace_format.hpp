// On-disk flight-recorder trace: a fixed header followed by raw pct_event
// records sorted by seq. Little-endian, same-machine format; version-checked.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

extern "C" {
#include "../bpf/pct_shared.h"
}

namespace pct {

enum class Outcome : int32_t { Ok = 0, Crash, Hang, Error, SetupFailed };
const char *outcome_name(Outcome o);

inline constexpr char kTraceMagic[8] = {'P', 'C', 'T', 'T', 'R', 'A', 'C', 'E'};
inline constexpr uint32_t kTraceVersion = 6;
inline constexpr size_t kCommandLen = 1024;

struct TraceHeader {
    char magic[8];
    uint32_t version;
    uint32_t event_size;     // sizeof(pct_event) when written
    uint64_t nr_events;      // records that follow
    uint64_t nr_dropped;     // ring buffer overflows: trace incomplete if > 0
    uint64_t nr_threads;
    uint64_t slice_ns;
    uint64_t seed;           // this run's seed: replays its priorities and change points
    uint32_t target_cpu;
    uint32_t run_index;      // 1-based run number within the session
    int32_t outcome;         // pct::Outcome
    int32_t outcome_code;    // signal number or exit code
    int64_t start_unix_ns;   // wall clock at run start
    char command[kCommandLen];  // argv joined with spaces, NUL-terminated
    // ---- v2: PCT parameters ----
    uint64_t session_seed;
    uint32_t depth;          // 0 = FIFO
    uint32_t nr_change_points;
    uint64_t k;              // step-count estimate change points were drawn from
    uint64_t change_points[PCT_MAX_CHANGE_POINTS];
    uint64_t preempt_ns;     // mean preemption-timer interval (0 = off)
    uint64_t starve_ns;
    uint64_t nr_steps;       // steps actually taken this run
    uint64_t nr_change_points_hit;
    // ---- v3: instruction-count steps ----
    uint64_t instr_period;   // user instructions per step (0 = off)
    // ---- v4: failure bucket ----
    char failure_sig[256];   // signature of the failure (empty if the run passed)
    // ---- v5: replay settings ----
    uint32_t instr_per_thread;  // 1: per-thread instruction counters, 0: one per CPU
    uint32_t starve_ms_unused;  // reserved
    // ---- v6: multi-core mode ----
    uint32_t nr_cpus;           // target CPUs (1 = single-CPU mode, target_cpu)
    uint32_t cpus[8];           // PCT_MAX_CPUS
    uint32_t _pad6;
};

// Header size of each supported version (older versions are a prefix).
size_t trace_header_size(uint32_t version);

struct Trace {
    TraceHeader hdr{};
    std::vector<pct_event> events;
};

const char *event_type_name(uint16_t type);
const char *futex_op_name(uint64_t op);
const char *prio_reason_name(uint32_t reason);

bool write_trace(const std::string &path, const TraceHeader &hdr,
                 const std::vector<pct_event> &events, std::string *err);
bool read_trace(const std::string &path, Trace &out, std::string *err);

}  // namespace pct
