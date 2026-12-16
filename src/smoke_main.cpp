// Phase 0 smoke test: load the pct_smoke sched_ext scheduler in partial-switch
// mode, run one command under SCHED_EXT, then unload and report.
//
//   sudo ./build/pct_smoke -- ./build/bench/lost_update
//
// Uses plain libbpf object APIs instead of a bpftool skeleton: Ubuntu 24.04
// ships libbpf 1.3, and skeletons from the installed bpftool (v7.7) expect
// libbpf >= 1.5 struct layouts. This sidesteps that mismatch.

#include <bpf/libbpf.h>
#include <sched.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include "../bpf/smoke_shared.h"
}

#ifndef SCHED_EXT
#define SCHED_EXT 7
#endif

#ifndef SMOKE_BPF_OBJ
#define SMOKE_BPF_OBJ "smoke.bpf.o"
#endif

namespace {

std::string read_scx_state() {
    std::ifstream f("/sys/kernel/sched_ext/state");
    std::string s;
    if (!f || !(f >> s)) return "unavailable";
    return s;
}

const char *exit_kind_name(int kind) {
    switch (kind) {
    case 0: return "NONE (still loaded?)";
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
    fprintf(stderr, "usage: %s [--obj path/to/smoke.bpf.o] -- command [args...]\n", prog);
}

}  // namespace

int main(int argc, char **argv) {
    const char *obj_path = SMOKE_BPF_OBJ;
    int cmd_idx = -1;
    for (int i = 1; i < argc; i++) {
        std::string_view a = argv[i];
        if (a == "--obj" && i + 1 < argc) {
            obj_path = argv[++i];
        } else if (a == "--") {
            cmd_idx = i + 1;
            break;
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (cmd_idx < 0 || cmd_idx >= argc) {
        usage(argv[0]);
        return 2;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "error: loading a sched_ext scheduler needs root (CAP_BPF + CAP_SYS_ADMIN)\n");
        return 1;
    }
    std::string state = read_scx_state();
    if (state != "disabled") {
        fprintf(stderr, "error: sched_ext state is '%s'; another scheduler may be loaded\n",
                state.c_str());
        return 1;
    }

    setvbuf(stdout, nullptr, _IOLBF, 0);
    libbpf_set_print(libbpf_print);

    bpf_object *obj = bpf_object__open_file(obj_path, nullptr);
    if (!obj) {
        fprintf(stderr, "error: open %s: %s\n", obj_path, strerror(errno));
        return 1;
    }
    if (int err = bpf_object__load(obj)) {
        fprintf(stderr, "error: load (verifier/BTF): %s\n", strerror(-err));
        bpf_object__close(obj);
        return 1;
    }

    // The .bss map holds `struct smoke_stats`. Read it with a map lookup
    // syscall: with plain bpf_object__load (no skeleton), libbpf 1.3 does not
    // remap .bss to the kernel map, so bpf_map__initial_value() is a stale
    // pre-load copy.
    bpf_map *bss = nullptr;
    bpf_map *map;
    bpf_object__for_each_map(map, obj) {
        std::string_view name = bpf_map__name(map);
        if (name.size() >= 4 && name.substr(name.size() - 4) == ".bss") bss = map;
    }
    std::vector<char> bss_buf(bss ? bpf_map__value_size(bss) : 0);
    auto read_stats = [&]() -> const smoke_stats * {
        const __u32 key = 0;
        if (bpf_map__lookup_elem(bss, &key, sizeof(key), bss_buf.data(), bss_buf.size(), 0))
            return nullptr;
        return reinterpret_cast<const smoke_stats *>(bss_buf.data());
    };
    bpf_map *ops = bpf_object__find_map_by_name(obj, "smoke_ops");
    if (!bss || bss_buf.size() < sizeof(smoke_stats) || !ops) {
        fprintf(stderr, "error: missing .bss or smoke_ops map in object\n");
        bpf_object__close(obj);
        return 1;
    }

    bpf_link *link = bpf_map__attach_struct_ops(ops);
    if (!link) {
        fprintf(stderr, "error: attach struct_ops: %s\n", strerror(errno));
        bpf_object__close(obj);
        return 1;
    }
    printf("[smoke] scheduler attached, sched_ext state = %s\n", read_scx_state().c_str());

    pid_t child = fork();
    if (child < 0) {
        perror("fork");
        bpf_link__destroy(link);
        bpf_object__close(obj);
        return 1;
    }
    if (child == 0) {
        sched_param sp{};
        if (sched_setscheduler(0, SCHED_EXT, &sp) != 0) {
            fprintf(stderr, "[smoke] sched_setscheduler(SCHED_EXT): %s\n", strerror(errno));
            _exit(126);
        }
        execvp(argv[cmd_idx], &argv[cmd_idx]);
        fprintf(stderr, "[smoke] exec %s: %s\n", argv[cmd_idx], strerror(errno));
        _exit(127);
    }

    // Ctrl-C reaches the child through the terminal's process group; the
    // loader keeps going so it can still detach cleanly.
    signal(SIGINT, SIG_IGN);

    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }

    printf("[smoke] target ");
    if (WIFEXITED(status))
        printf("exited with code %d\n", WEXITSTATUS(status));
    else if (WIFSIGNALED(status))
        printf("killed by signal %d (%s)\n", WTERMSIG(status), strsignal(WTERMSIG(status)));

    const smoke_stats *stats = read_stats();
    if (!stats) {
        fprintf(stderr, "[smoke] error: reading .bss map: %s\n", strerror(errno));
        bpf_link__destroy(link);
        bpf_object__close(obj);
        return 1;
    }
    printf("[smoke] tasks enabled under SCHED_EXT: %llu\n",
           (unsigned long long)stats->nr_enabled);
    printf("[smoke] enqueued: %llu  direct-to-idle: %llu  dispatched: %llu\n",
           (unsigned long long)stats->nr_enqueued,
           (unsigned long long)stats->nr_local_direct,
           (unsigned long long)stats->nr_dispatched);

    bpf_link__destroy(link);
    // ops.exit() ran during unregister; re-read to pick up the exit record.
    if (const smoke_stats *after = read_stats()) stats = after;
    printf("[smoke] detached, exit kind = %s", exit_kind_name(stats->exit.kind));
    if (stats->exit.reason[0]) printf(", reason = \"%s\"", stats->exit.reason);
    if (stats->exit.msg[0]) printf(", msg = \"%s\"", stats->exit.msg);
    printf("\n[smoke] sched_ext state now = %s\n", read_scx_state().c_str());

    // kind 0 would mean we never saw ops.exit() run, i.e. the read is wrong.
    bool ok = stats->nr_enabled > 0 && stats->exit.kind > 0 && stats->exit.kind < 1024;
    bpf_object__close(obj);
    if (!ok) {
        fprintf(stderr, "[smoke] FAIL: no tasks ran under SCHED_EXT or scheduler errored\n");
        return 1;
    }
    printf("[smoke] PASS\n");
    return 0;
}
