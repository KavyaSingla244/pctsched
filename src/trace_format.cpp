#include "trace_format.hpp"

#include <cerrno>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <memory>

namespace pct {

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

const char *event_type_name(uint16_t type) {
    switch (type) {
    case PCT_EV_CREATE: return "CREATE";
    case PCT_EV_EXIT: return "EXIT";
    case PCT_EV_WAKEUP: return "WAKEUP";
    case PCT_EV_RUNNING: return "RUNNING";
    case PCT_EV_STOPPING: return "STOPPING";
    case PCT_EV_BLOCK: return "BLOCK";
    case PCT_EV_FUTEX_ENTER: return "FUTEX_ENTER";
    case PCT_EV_FUTEX_EXIT: return "FUTEX_EXIT";
    case PCT_EV_PRIO: return "PRIO";
    default: return "UNKNOWN";
    }
}

const char *prio_reason_name(uint32_t reason) {
    switch (reason) {
    case PCT_PRIO_R_INITIAL: return "initial";
    case PCT_PRIO_R_CHANGE_POINT: return "change point";
    case PCT_PRIO_R_STARVED: return "starvation guard";
    default: return "?";
    }
}

const char *futex_op_name(uint64_t op) {
    // Strip FUTEX_PRIVATE_FLAG (128) and FUTEX_CLOCK_REALTIME (256).
    switch (op & ~uint64_t{128 | 256}) {
    case 0: return "WAIT";
    case 1: return "WAKE";
    case 3: return "REQUEUE";
    case 4: return "CMP_REQUEUE";
    case 5: return "WAKE_OP";
    case 6: return "LOCK_PI";
    case 7: return "UNLOCK_PI";
    case 8: return "TRYLOCK_PI";
    case 9: return "WAIT_BITSET";
    case 10: return "WAKE_BITSET";
    case 11: return "WAIT_REQUEUE_PI";
    case 12: return "CMP_REQUEUE_PI";
    case 13: return "LOCK_PI2";
    default: return "OTHER";
    }
}

size_t trace_header_size(uint32_t version) {
    switch (version) {
    case 2: return offsetof(TraceHeader, instr_period);
    case 3: return offsetof(TraceHeader, failure_sig);
    case 4: return offsetof(TraceHeader, instr_per_thread);
    case 5: return offsetof(TraceHeader, nr_cpus);
    case 6: return sizeof(TraceHeader);
    default: return 0;
    }
}

namespace {
struct FileCloser {
    void operator()(FILE *f) const { if (f) fclose(f); }
};
using File = std::unique_ptr<FILE, FileCloser>;
}  // namespace

bool write_trace(const std::string &path, const TraceHeader &hdr_in,
                 const std::vector<pct_event> &events, std::string *err) {
    TraceHeader hdr = hdr_in;
    memcpy(hdr.magic, kTraceMagic, sizeof(hdr.magic));
    hdr.version = kTraceVersion;
    hdr.event_size = sizeof(pct_event);
    hdr.nr_events = events.size();
    hdr.command[kCommandLen - 1] = '\0';

    std::string tmp = path + ".tmp";
    File f(fopen(tmp.c_str(), "wb"));
    if (!f) {
        if (err) *err = tmp + ": " + strerror(errno);
        return false;
    }
    bool ok = fwrite(&hdr, sizeof(hdr), 1, f.get()) == 1 &&
              (events.empty() ||
               fwrite(events.data(), sizeof(pct_event), events.size(), f.get()) == events.size());
    ok = (fflush(f.get()) == 0) && ok;
    f.reset();
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        if (err) *err = path + ": " + strerror(errno);
        remove(tmp.c_str());
        return false;
    }
    return true;
}

bool read_trace(const std::string &path, Trace &out, std::string *err) {
    File f(fopen(path.c_str(), "rb"));
    if (!f) {
        if (err) *err = path + ": " + strerror(errno);
        return false;
    }
    // Read the fixed prefix (magic + version) first, then the rest of the
    // header for that version; fields newer than the file stay zero.
    out.hdr = TraceHeader{};
    const size_t prefix = offsetof(TraceHeader, event_size);
    if (fread(&out.hdr, prefix, 1, f.get()) != 1) {
        if (err) *err = path + ": truncated header";
        return false;
    }
    if (memcmp(out.hdr.magic, kTraceMagic, sizeof(kTraceMagic)) != 0) {
        if (err) *err = path + ": not a pctsched trace";
        return false;
    }
    size_t hsize = trace_header_size(out.hdr.version);
    if (hsize && fread(reinterpret_cast<char *>(&out.hdr) + prefix, hsize - prefix, 1, f.get()) != 1) {
        if (err) *err = path + ": truncated header";
        return false;
    }
    if (!hsize || out.hdr.event_size != sizeof(pct_event)) {
        if (err)
            *err = path + ": unsupported trace version " + std::to_string(out.hdr.version) +
                   " / event size " + std::to_string(out.hdr.event_size);
        return false;
    }
    out.hdr.command[kCommandLen - 1] = '\0';
    out.events.resize(out.hdr.nr_events);
    if (!out.events.empty() &&
        fread(out.events.data(), sizeof(pct_event), out.events.size(), f.get()) !=
            out.events.size()) {
        if (err) *err = path + ": truncated event data";
        return false;
    }
    return true;
}

}  // namespace pct
