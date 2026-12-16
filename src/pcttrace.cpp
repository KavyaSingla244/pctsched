// pcttrace: inspect pctsched flight-recorder traces. Needs no root.
//
//   pcttrace info     FILE           header + per-thread summary
//   pcttrace dump     FILE           every event, one per line
//   pcttrace schedule FILE           the run order as a list of ltids
//   pcttrace perfetto FILE [OUT]     Chrome Trace JSON for ui.perfetto.dev
//                                    (OUT defaults to FILE with .json)

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "trace_format.hpp"

using namespace pct;

namespace {

int usage() {
    fprintf(stderr,
            "usage: pcttrace info|dump|schedule FILE\n"
            "       pcttrace perfetto FILE [OUT.json]\n");
    return 2;
}

bool load(const char *path, Trace &t) {
    std::string err;
    if (!read_trace(path, t, &err)) {
        fprintf(stderr, "error: %s\n", err.c_str());
        return false;
    }
    return true;
}

double rel_us(const Trace &t, uint64_t ts) {
    uint64_t t0 = t.events.empty() ? ts : t.events.front().ts_ns;
    return (static_cast<double>(ts) - static_cast<double>(t0)) / 1000.0;
}

std::string describe_args(const pct_event &e) {
    char buf[128];
    switch (e.type) {
    case PCT_EV_CREATE:
        snprintf(buf, sizeof(buf), "tgid=%" PRIu64, uint64_t{e.arg0});
        return buf;
    case PCT_EV_STOPPING:
        return e.arg0 ? "preempted" : "blocked/yielded";
    case PCT_EV_FUTEX_ENTER:
        snprintf(buf, sizeof(buf), "op=%s uaddr=0x%" PRIx64, futex_op_name(e.arg1), uint64_t{e.arg0});
        return buf;
    case PCT_EV_FUTEX_EXIT:
        snprintf(buf, sizeof(buf), "ret=%" PRId64, static_cast<int64_t>(e.arg0));
        return buf;
    case PCT_EV_PRIO:
        snprintf(buf, sizeof(buf), "prio=%" PRIu64 " (%s, step %" PRIu64 ")", uint64_t{e.arg0},
                 prio_reason_name(PCT_PRIO_ARG_REASON(e.arg1)),
                 uint64_t{PCT_PRIO_ARG_STEP(e.arg1)});
        return buf;
    case PCT_EV_WAKEUP:
    case PCT_EV_BLOCK:
        snprintf(buf, sizeof(buf), "flags=0x%" PRIx64, uint64_t{e.arg0});
        return buf;
    default:
        return "";
    }
}

void print_header(const Trace &t) {
    const TraceHeader &h = t.hdr;
    printf("command:   %s\n", h.command);
    printf("run:       %u   outcome: %s", h.run_index, outcome_name(static_cast<Outcome>(h.outcome)));
    if (static_cast<Outcome>(h.outcome) == Outcome::Crash) printf(" (%s)", strsignal(h.outcome_code));
    if (static_cast<Outcome>(h.outcome) == Outcome::Error) printf(" (exit %d)", h.outcome_code);
    printf("\ncpu:       %u   slice: %" PRIu64 "us   run seed: 0x%016" PRIx64 "\n", h.target_cpu,
           h.slice_ns / 1000, h.seed);
    printf("threads:   %" PRIu64 "   events: %" PRIu64 "   dropped: %" PRIu64 "%s\n", h.nr_threads,
           h.nr_events, h.nr_dropped, h.nr_dropped ? "  (INCOMPLETE: not replayable)" : "");
    if (h.depth == 0) {
        printf("mode:      FIFO (no exploration)\n");
    } else {
        printf("pct:       depth %u   k %" PRIu64 "   change points [", h.depth, h.k);
        for (uint32_t i = 0; i < h.nr_change_points && i < PCT_MAX_CHANGE_POINTS; i++)
            printf("%s%" PRIu64, i ? "," : "", h.change_points[i]);
        printf("]   hit %" PRIu64 "   steps %" PRIu64 "\n", h.nr_change_points_hit, h.nr_steps);
        printf("timer:     %" PRIu64 "us mean   instr period: %" PRIu64 "   starve guard: %" PRIu64
               "ms   session seed: 0x%016" PRIx64 "\n",
               h.preempt_ns / 1000, h.instr_period, h.starve_ns / 1'000'000, h.session_seed);
        if (h.version >= 6 && h.nr_cpus > 1) {
            printf("cpus:      ");
            for (uint32_t i = 0; i < h.nr_cpus && i < 8; i++) printf("%s%u", i ? "," : "", h.cpus[i]);
            printf("  (multi-core mode)\n");
        }
        if (h.failure_sig[0]) printf("failure:   %.*s\n", int(sizeof(h.failure_sig)), h.failure_sig);
    }
    if (!t.events.empty())
        printf("duration:  %.1fus\n", rel_us(t, t.events.back().ts_ns));
}

int cmd_info(const Trace &t) {
    print_header(t);
    struct Per {
        int tid = 0;
        unsigned runs = 0, preempted = 0, futex_waits = 0, futex_wakes = 0;
    };
    std::map<int, Per> per;
    unsigned counts[PCT_EV__MAX] = {};
    for (const auto &e : t.events) {
        if (e.type < PCT_EV__MAX) counts[e.type]++;
        Per &p = per[e.ltid];
        p.tid = e.tid;
        if (e.type == PCT_EV_RUNNING) p.runs++;
        if (e.type == PCT_EV_STOPPING && e.arg0) p.preempted++;
        if (e.type == PCT_EV_FUTEX_ENTER) {
            std::string_view op = futex_op_name(e.arg1);
            if (op.starts_with("WAIT")) p.futex_waits++;
            if (op.starts_with("WAKE")) p.futex_wakes++;
        }
    }
    printf("\nevents by type:");
    for (int ty = 1; ty < PCT_EV__MAX; ty++) printf(" %s=%u", event_type_name(ty), counts[ty]);
    printf("\n\n  %-5s %-8s %6s %10s %12s %12s\n", "ltid", "tid", "runs", "preempted",
           "futex_waits", "futex_wakes");
    for (const auto &[ltid, p] : per)
        printf("  %-5d %-8d %6u %10u %12u %12u\n", ltid, p.tid, p.runs, p.preempted,
               p.futex_waits, p.futex_wakes);
    return 0;
}

int cmd_dump(const Trace &t) {
    print_header(t);
    printf("\n%8s %12s %5s %5s %-12s %s\n", "seq", "time_us", "ltid", "cpu", "event", "args");
    for (const auto &e : t.events)
        printf("%8" PRIu64 " %12.3f %5d %5u %-12s %s\n", uint64_t{e.seq}, rel_us(t, e.ts_ns), e.ltid, e.cpu,
               event_type_name(e.type), describe_args(e).c_str());
    return 0;
}

// The schedule as replay will see it: which logical thread got the CPU, in
// order, with how each turn ended.
int cmd_schedule(const Trace &t) {
    std::vector<std::string> turns;
    std::map<int, size_t> open;  // ltid -> index into turns
    for (const auto &e : t.events) {
        if (e.type == PCT_EV_RUNNING) {
            open[e.ltid] = turns.size();
            turns.push_back(std::to_string(e.ltid));
        } else if (e.type == PCT_EV_STOPPING) {
            auto it = open.find(e.ltid);
            if (it != open.end()) {
                turns[it->second] += e.arg0 ? "p" : "b";
                open.erase(it);
            }
        } else if (e.type == PCT_EV_PRIO && PCT_PRIO_ARG_REASON(e.arg1) != PCT_PRIO_R_INITIAL) {
            auto it = open.find(e.ltid);
            if (it != open.end())
                turns[it->second] += PCT_PRIO_ARG_REASON(e.arg1) == PCT_PRIO_R_CHANGE_POINT ? "*" : "!";
        }
    }
    printf("# %zu turns; each is <ltid><marks><how it ended>: * = change point, ! = starvation "
           "demotion,\n#   p = preempted, b = blocked/yielded/exited\n",
           turns.size());
    for (size_t i = 0; i < turns.size(); i++)
        printf("%s%s", turns[i].c_str(), (i + 1) % 20 == 0 || i + 1 == turns.size() ? "\n" : " ");
    return 0;
}

// ---- Chrome Trace JSON (opens in ui.perfetto.dev and chrome://tracing) ----

std::string json_escape(std::string_view s) {
    std::string out;
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char b[8];
                snprintf(b, sizeof(b), "\\u%04x", c);
                out += b;
            } else {
                out += c;
            }
        }
    }
    return out;
}

class JsonOut {
public:
    explicit JsonOut(FILE *f) : f_(f) { fputs("{\"displayTimeUnit\":\"ns\",\"traceEvents\":[\n", f_); }
    ~JsonOut() { fputs("\n]}\n", f_); }

    void raw(const std::string &obj) {
        if (!first_) fputs(",\n", f_);
        first_ = false;
        fputs(obj.c_str(), f_);
    }

private:
    FILE *f_;
    bool first_ = true;
};

int track(int ltid) { return ltid + 1; }  // Perfetto dislikes tid 0

int cmd_perfetto(const Trace &t, const std::string &out_path) {
    FILE *f = fopen(out_path.c_str(), "w");
    if (!f) {
        perror(out_path.c_str());
        return 1;
    }
    {
        JsonOut j(f);
        char b[512];
        auto ts = [&](uint64_t ns) { return rel_us(t, ns); };

        snprintf(b, sizeof(b),
                 "{\"ph\":\"M\",\"pid\":1,\"name\":\"process_name\",\"args\":{\"name\":\"%s [%s]\"}}",
                 json_escape(t.hdr.command).c_str(),
                 outcome_name(static_cast<Outcome>(t.hdr.outcome)));
        j.raw(b);

        std::map<int, int> tids;
        for (const auto &e : t.events) tids.emplace(e.ltid, e.tid);
        for (const auto &[ltid, tid] : tids) {
            snprintf(b, sizeof(b),
                     "{\"ph\":\"M\",\"pid\":1,\"tid\":%d,\"name\":\"thread_name\","
                     "\"args\":{\"name\":\"ltid %d (tid %d)\"}}",
                     track(ltid), ltid, tid);
            j.raw(b);
            snprintf(b, sizeof(b),
                     "{\"ph\":\"M\",\"pid\":1,\"tid\":%d,\"name\":\"thread_sort_index\","
                     "\"args\":{\"sort_index\":%d}}",
                     track(ltid), ltid);
            j.raw(b);
        }

        struct Open {
            uint64_t ts = 0, seq = 0;
        };
        std::map<int, Open> running, blocked;
        uint64_t end_ts = t.events.empty() ? 0 : t.events.back().ts_ns;

        auto slice = [&](const char *name, const char *cat, int ltid, const Open &o,
                         uint64_t end, uint64_t end_seq, const char *how) {
            snprintf(b, sizeof(b),
                     "{\"ph\":\"X\",\"pid\":1,\"tid\":%d,\"name\":\"%s\",\"cat\":\"%s\","
                     "\"ts\":%.3f,\"dur\":%.3f,\"args\":{\"seq\":\"%" PRIu64 "-%" PRIu64
                     "\",\"ended\":\"%s\"}}",
                     track(ltid), name, cat, ts(o.ts), (end - o.ts) / 1000.0, o.seq, end_seq, how);
            j.raw(b);
        };
        auto instant = [&](const pct_event &e, const char *name, const std::string &args) {
            snprintf(b, sizeof(b),
                     "{\"ph\":\"i\",\"s\":\"t\",\"pid\":1,\"tid\":%d,\"name\":\"%s\",\"cat\":\"event\","
                     "\"ts\":%.3f,\"args\":{\"seq\":%" PRIu64 ",\"detail\":\"%s\"}}",
                     track(e.ltid), name, ts(e.ts_ns), uint64_t{e.seq}, json_escape(args).c_str());
            j.raw(b);
        };

        for (const auto &e : t.events) {
            switch (e.type) {
            case PCT_EV_RUNNING:
                running[e.ltid] = {e.ts_ns, uint64_t{e.seq}};
                break;
            case PCT_EV_STOPPING:
                if (auto it = running.find(e.ltid); it != running.end()) {
                    slice(e.arg0 ? "run (preempted)" : "run", "sched", e.ltid, it->second,
                          e.ts_ns, e.seq, e.arg0 ? "preempted" : "blocked/yielded");
                    running.erase(it);
                }
                if (e.arg0) instant(e, "preempted", "");
                break;
            case PCT_EV_BLOCK:
                blocked[e.ltid] = {e.ts_ns, uint64_t{e.seq}};
                break;
            case PCT_EV_WAKEUP:
                if (auto it = blocked.find(e.ltid); it != blocked.end()) {
                    slice("blocked", "wait", e.ltid, it->second, e.ts_ns, e.seq, "woken");
                    blocked.erase(it);
                }
                break;
            case PCT_EV_CREATE:
                instant(e, "thread start", describe_args(e));
                break;
            case PCT_EV_EXIT:
                instant(e, "thread exit", "");
                break;
            case PCT_EV_FUTEX_ENTER: {
                std::string name = std::string("futex ") + futex_op_name(e.arg1);
                instant(e, name.c_str(), describe_args(e));
                break;
            }
            case PCT_EV_FUTEX_EXIT:
                instant(e, "futex return", describe_args(e));
                break;
            case PCT_EV_PRIO: {
                uint32_t why = PCT_PRIO_ARG_REASON(e.arg1);
                const char *name = why == PCT_PRIO_R_CHANGE_POINT ? "CHANGE POINT"
                                   : why == PCT_PRIO_R_STARVED    ? "starvation demotion"
                                                                  : "initial priority";
                instant(e, name, describe_args(e));
                break;
            }
            default:
                break;
            }
        }
        // Close whatever was still open when the trace ended (e.g. a hang).
        for (const auto &[ltid, o] : running)
            slice("run", "sched", ltid, o, end_ts, o.seq, "trace end");
        for (const auto &[ltid, o] : blocked)
            slice("blocked", "wait", ltid, o, end_ts, o.seq, "trace end (never woken)");
    }
    fclose(f);
    printf("wrote %s (%zu events) - open it at https://ui.perfetto.dev\n", out_path.c_str(),
           t.events.size());
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 3) return usage();
    std::string_view cmd = argv[1];
    Trace t;
    if (!load(argv[2], t)) return 1;
    if (cmd == "info") return cmd_info(t);
    if (cmd == "dump") return cmd_dump(t);
    if (cmd == "schedule") return cmd_schedule(t);
    if (cmd == "perfetto") {
        std::string out = argc > 3 ? argv[3] : std::string(argv[2]);
        if (argc <= 3) {
            if (auto dot = out.rfind(".pcttrace"); dot != std::string::npos) out.erase(dot);
            out += ".json";
        }
        return cmd_perfetto(t, out);
    }
    return usage();
}
