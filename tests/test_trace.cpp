// Round-trip a synthetic trace through write_trace/read_trace and leave it on
// disk for the pcttrace CLI checks in CTest. No BPF or root needed.
#include <cstdio>
#include <cstring>
#include <string>

#include "trace_format.hpp"

using namespace pct;

#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            fprintf(stderr, "%s:%d CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            return 1;                                               \
        }                                                           \
    } while (0)

int main(int argc, char **argv) {
    std::string path = argc > 1 ? argv[1] : "synthetic.pcttrace";
    std::vector<pct_event> ev;
    uint64_t seq = 0, ts = 1'000'000;
    auto add = [&](uint16_t type, int ltid, uint64_t a0 = 0, uint64_t a1 = 0) {
        pct_event e{};
        e.seq = seq++;
        e.ts_ns = ts;
        ts += 10'000;
        e.arg0 = a0;
        e.arg1 = a1;
        e.ltid = ltid;
        e.tid = 1000 + ltid;
        e.type = type;
        e.cpu = 11;
        ev.push_back(e);
    };
    // main creates a worker; worker contends on a futex; main is preempted once.
    add(PCT_EV_CREATE, 0, 1000);
    add(PCT_EV_RUNNING, 0);
    add(PCT_EV_CREATE, 1, 1000);
    add(PCT_EV_WAKEUP, 1);
    add(PCT_EV_PRIO, 0, 1, PCT_PRIO_ARG(PCT_PRIO_R_CHANGE_POINT, 5));
    add(PCT_EV_STOPPING, 0, 1);  // preempted
    add(PCT_EV_RUNNING, 1);
    add(PCT_EV_FUTEX_ENTER, 1, 0x7fff0000, 128 /* WAIT|PRIVATE */);
    add(PCT_EV_STOPPING, 1, 0);
    add(PCT_EV_BLOCK, 1);
    add(PCT_EV_RUNNING, 0);
    add(PCT_EV_FUTEX_ENTER, 0, 0x7fff0000, 129 /* WAKE|PRIVATE */);
    add(PCT_EV_WAKEUP, 1);
    add(PCT_EV_FUTEX_EXIT, 0, 1);
    add(PCT_EV_STOPPING, 0, 0);
    add(PCT_EV_RUNNING, 1);
    add(PCT_EV_FUTEX_EXIT, 1, 0);
    add(PCT_EV_STOPPING, 1, 0);
    add(PCT_EV_EXIT, 1);

    TraceHeader h{};
    h.nr_threads = 2;
    h.slice_ns = 5'000'000;
    h.target_cpu = 11;
    h.run_index = 7;
    h.outcome = static_cast<int32_t>(Outcome::Crash);
    h.outcome_code = 6;
    snprintf(h.command, sizeof(h.command), "%s", "./synthetic \"quoted\" arg");
    h.depth = 2;
    h.k = 40;
    h.nr_change_points = 1;
    h.change_points[0] = 5;
    h.nr_change_points_hit = 1;
    h.seed = 0xabcdef;

    std::string err;
    CHECK(write_trace(path, h, ev, &err));
    Trace t;
    CHECK(read_trace(path, t, &err));
    CHECK(t.hdr.version == kTraceVersion);
    CHECK(t.hdr.nr_events == ev.size());
    CHECK(t.hdr.run_index == 7);
    CHECK(t.hdr.depth == 2 && t.hdr.k == 40 && t.hdr.change_points[0] == 5);
    CHECK(std::string(t.hdr.command) == h.command);
    CHECK(t.events.size() == ev.size());
    CHECK(memcmp(t.events.data(), ev.data(), ev.size() * sizeof(pct_event)) == 0);

    // Corrupt magic must be rejected.
    FILE *f = fopen(path.c_str(), "r+b");
    CHECK(f);
    fputc('X', f);
    fclose(f);
    Trace bad;
    CHECK(!read_trace(path, bad, &err));
    CHECK(write_trace(path, h, ev, &err));  // restore for the CLI tests

    printf("trace round-trip OK (%zu events) -> %s\n", ev.size(), path.c_str());
    return 0;
}
