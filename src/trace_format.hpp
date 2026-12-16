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
inline constexpr uint32_t kTraceVersion = 1;
inline constexpr size_t kCommandLen = 1024;

struct TraceHeader {
    char magic[8];
    uint32_t version;
    uint32_t event_size;     // sizeof(pct_event) when written
    uint64_t nr_events;      // records that follow
    uint64_t nr_dropped;     // ring buffer overflows: trace incomplete if > 0
    uint64_t nr_threads;
    uint64_t slice_ns;
    uint64_t seed;           // 0 until Phase 3 adds randomness
    uint32_t target_cpu;
    uint32_t run_index;      // 1-based run number within the session
    int32_t outcome;         // pct::Outcome
    int32_t outcome_code;    // signal number or exit code
    int64_t start_unix_ns;   // wall clock at run start
    char command[kCommandLen];  // argv joined with spaces, NUL-terminated
};

struct Trace {
    TraceHeader hdr{};
    std::vector<pct_event> events;
};

const char *event_type_name(uint16_t type);
const char *futex_op_name(uint64_t op);

bool write_trace(const std::string &path, const TraceHeader &hdr,
                 const std::vector<pct_event> &events, std::string *err);
bool read_trace(const std::string &path, Trace &out, std::string *err);

}  // namespace pct
