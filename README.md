# pctsched

[![ci](../../actions/workflows/ci.yml/badge.svg)](../../actions/workflows/ci.yml)

**Find concurrency bugs by taking over the Linux scheduler.**

pctsched runs an unmodified multithreaded program many times under its own
kernel scheduler, written in eBPF with
[sched_ext](https://docs.kernel.org/scheduler/sched-ext.html). Every run gets a
different, deliberately adversarial thread interleaving chosen by the PCT
algorithm (*Probabilistic Concurrency Testing*). When a run crashes or hangs,
pctsched reports the stack of every thread, saves the full schedule, and can
replay that exact schedule until it fails again, then hand you a core dump in GDB.

No recompilation, no instrumentation, no special runtime: if it runs on Linux,
pctsched can test it.

```text
$ sudo build/pctsched --runs 1000 --stop-on-failure --trace-dir traces -- ./order_violation
[run 2] crash (Segmentation fault)  seed=0x6e1acde931badc00 k=13 cps=[6,9] steps=5 threads=2
  bug #1 (new): crash SIGSEGV in worker
  SIGSEGV in thread 1 (tid 1118935), fault address 0x0
      worker+0x17 (order_violation.c:13) [order_violation]
      start_thread+0x384 (pthread_create.c:447) [libc.so.6]
      clone3+0x2c (clone3.S:78) [libc.so.6]
  trace: traces/run-000002-crash.pcttrace (30 events)
[pctsched] failure rate 50.00%, first failure at run 2

$ sudo build/pctsched --replay traces/run-000002-crash.pcttrace --runs 10
[pctsched] replay: 10/10 runs reproduced "crash SIGSEGV in worker"
```

Under Linux's own scheduler this bug fired **0 times in 2000 runs** of the baseline.

## Results

### Real applications: equal time against `rr --chaos`

Five known bugs in real programs from the
[SCTBench](https://github.com/mc-imperial/sctbench) suite, plus one bug-free
control. Every tool got the same wall-clock budget per program (2 min; 5 min
for pbzip2, whose runs take ~1 s). Full data:
[eval/results/realapps.md](eval/results/realapps.md).

| program (known bug) | Linux | Linux + stress-ng | rr --chaos | **pctsched** | pctsched, 2 CPUs |
|---|---|---|---|---|---|
| **pbzip2 0.9.4**: queue freed while a consumer still uses its mutex | 0 / 302 | 0 / 1902 | 0 / 397 | **28 / 528, first after 4.6 s** | 0 / 285 |
| **StringBuffer** (JDK 1.4 port): atomicity violation in `append` | 0.8 % | 1.1 % | 26 % | **51 %** | 12 % |
| **aget**: progress log races the download threads | **4.7 %** | 0.03 % | 0 / 683 | 1 / 14 137 | 1.0 % |
| **qsort_mt**: race between sorting threads | 0.01 % | **0.31 %** | 0 / 683 | 1 / 17 400 | 0.05 % |
| **SafeStack**: lock-free stack | 0 | 0 | 0 | 0 | 0 |
| bzip2smp (no known bug) | 0 | 0 | 0 | 0 | 0 |
| **bugs found** | 3 / 5 | 3 / 5 | 1 / 5 | **4 / 5** | 3 / 5 |

- pctsched is the **only tool that triggered the pbzip2 crash**: a worker thread
  faults in `pthread_mutex_lock` on the freed queue's mutex.
- On StringBuffer, the one bug rr finds, pctsched fails twice as often per run
  and runs ~30× more runs per second (≈130/s vs ≈5/s).
- The aget report ends at `save_log (Resume.c:102)`, the documented bug site.
- No tool raised a false alarm on the bug-free program.

### Benchmarks: 53 SCTBench programs and a bug corpus

Across 23 "hard" bugs (ones plain Linux rarely or never triggers), see
[eval/results/phase7.md](eval/results/phase7.md):

| tool | hard bugs found | slowdown (geomean, incl. setup) |
|---|---|---|
| Linux default | 7 | 1× |
| Linux + stress-ng on every CPU | **16** | 4.2× |
| rr --chaos | 3 | 22× |
| pctsched, 1 CPU, PCT depth 3 | 3 | 2.2× |
| pctsched, 2 CPUs | 11 | **1.8×** |

The honest reading: PCT dominates on **ordering bugs between whole thread
bodies** (an order violation in 41 % of runs vs 0 in 2000 under Linux; a token
ring at 50× stress-ng's rate). But most SCTBench bugs need a preemption
**between two adjacent statements**, and a scheduler can only switch threads at
its scheduling points. See [Limitations](#limitations).

## How it works

```mermaid
flowchart LR
    subgraph user["user space: pctsched"]
        L[launcher<br/>fork, pin, exec] --> S[supervisor<br/>timeouts, crash<br/>and hang oracle]
        S --> R[replay<br/>seed + change points]
        S --> T[(.pcttrace)]
        T --> P[pcttrace<br/>schedule, Perfetto]
        R --> G[core dump<br/>to GDB]
    end
    subgraph kernel["kernel: sched_ext BPF scheduler"]
        E[enqueue / dispatch<br/>highest PCT priority runs] --> C{step?<br/>syscall, clone,<br/>PMU overflow}
        C -->|change point| D[demote running<br/>thread, kick CPU]
        C --> RB[ring buffer<br/>every decision]
    end
    L -- "load + configure" --> E
    RB --> S
```

1. **Serialize.** The target's threads are pinned to one CPU (or N, with
   `--cpus`) and switched to the `SCHED_EXT` class, so the BPF program decides
   which of them runs. The rest of the system keeps the normal scheduler.
2. **PCT.** Each thread gets a random priority; the scheduler always runs the
   highest. At d−1 random *steps* the running thread is demoted below everyone.
   PCT guarantees that a bug of depth d is found with probability at least
   1/(n·k^(d−1)) per run (n threads, k steps). Steps are syscalls, thread
   creation, and overflows of a per-thread hardware **instruction counter**
   (every 1000 user instructions), because sched_ext cannot preempt at
   arbitrary instructions.
3. **Record.** Every enqueue, dispatch, preemption, block, futex wait and
   priority change goes through a BPF ring buffer into a compact `.pcttrace`
   file, exportable to [Perfetto](https://ui.perfetto.dev).
4. **Classify.** Crashes are caught in BPF at signal delivery with a build-id
   stack (`bpf_get_stack`) and symbolized offline (ELF symbols, DWARF lines,
   separate debug files). Hangs are detected when no thread makes progress;
   the supervisor reads every thread's stack and futex, resolves mutex owners
   and reports deadlock cycles
   (`deadlock take_a_then_b@lock_b take_b_then_a@lock_a`). Failures are
   deduplicated by signature.
5. **Replay.** A run is determined by its seed, step count and change points.
   `--replay` re-runs them (60–100 % reproduction in our evaluation, never a
   different failure) and `--core-dir` stops the crashing run under ptrace and
   writes a core file.

The project report, [docs/report.md](docs/report.md), covers the design
decisions, every experiment, and the dead ends (including why sub-tick
preemption needed a hardware counter).

## Quick start

**Requirements:** Linux ≥ 6.12 built with `CONFIG_SCHED_CLASS_EXT=y`, clang,
libbpf ≥ 1.3, bpftool, cmake ≥ 3.20, a C++20 compiler, and gdb for core
capture. Loading a scheduler needs root. `scripts/check_env.sh` checks all of
this.

```bash
scripts/check_env.sh                 # kernel, tools, BTF, PMU access
cmake -S . -B build && cmake --build build -j
ctest --test-dir build               # unit tests, no root needed

sudo scripts/demo.sh --pause         # 5-step walkthrough on a real bug
```

Test your own program:

```bash
# 1000 runs, PCT depth 3; failing runs saved as traces
sudo build/pctsched --runs 1000 --trace-dir traces -- ./my_program args

sudo build/pctsched --cpus 2 --runs 1000 -- ./my_program     # races that need real parallelism
sudo build/pctsched --replay traces/run-000004-crash.pcttrace --runs 10
sudo build/pctsched --replay traces/run-000004-crash.pcttrace --core-dir cores
gdb ./my_program cores/core-0001.<pid>

build/pcttrace schedule traces/run-000004-crash.pcttrace           # who ran when
build/pcttrace perfetto traces/run-000004-crash.pcttrace out.json  # open in ui.perfetto.dev
```

`build/pctsched --help` lists every option (depth, step source, seeds,
timeouts, JSON output). The target may be a wrapper script: frames in the
programs it `exec`s and in system libraries are still symbolized.

Without a sched_ext kernel you can still build and test everything that does
not load BPF: `cmake -S . -B build -DPCT_BUILD_BPF=OFF` (this is what CI runs).

## Limitations

- **Switch points are coarse.** A BPF scheduler switches threads at syscalls,
  wake-ups, timer ticks and counter overflows, with ~3 µs kick latency. Bugs
  whose window is a few instructions (most SCTBench bugs, SafeStack) are rarely
  hit on one CPU; `--cpus 2` and plain stress-ng do better there.
- **Replay is schedule replay, not full record/replay.** Inputs, time and
  signals are not recorded, so a run that depends on them may not reproduce
  (rr records them, at ~20× the cost).
- **No failure is not a proof.** PCT's guarantee is probabilistic and assumes
  the bug's depth is at most d.
- **Crash stacks use frame pointers.** A crash in a function's first
  instructions, before it sets up its frame, loses the caller's frame.
- Needs root and a sched_ext kernel; tested on x86-64 only.

## Repository layout

| path | what |
|---|---|
| `bpf/pct.bpf.c` | the sched_ext scheduler: PCT priorities, steps, change points, starvation guard, ring-buffer recorder, crash stacks |
| `src/pctsched.cpp` | run loop, oracles, deduplication, replay, JSON output |
| `src/launcher.cpp` | fork/pin/exec, PMU counters, ptrace capture mode |
| `src/symbolize.cpp`, `src/inspect.cpp` | ELF/DWARF symbolizer, hang and deadlock inspector |
| `src/trace_format.cpp`, `src/pcttrace.cpp` | `.pcttrace` format, schedule view, Perfetto export |
| `bench/own_bugs/` | ten small programs with known rare bugs, plus controls |
| `bench/sctbench/` | SCTBench programs and real applications (third-party, see below) |
| `eval/` | experiment drivers; `eval/results/` holds every table with its raw data and log |
| `tests/` | unit tests: trace round trip, Perfetto export, symbolizer, hang inspection, launcher |
| `scripts/` | environment check, root-step runner, demo |

## Reproducing the evaluation

| experiment | command | results |
|---|---|---|
| real applications vs rr | `sudo scripts/run_root.sh realapps` | [realapps.md](eval/results/realapps.md) |
| SCTBench + corpus, 8 tools | `sudo scripts/run_root.sh phase7` | [phase7.md](eval/results/phase7.md) |
| overhead (interleaved rounds) | `sudo scripts/run_root.sh overhead` | [overhead.md](eval/results/overhead.md) |
| race-window sweep | `sudo scripts/run_root.sh window` | [window-sweep.md](eval/results/window-sweep.md) |
| Linux baseline | `python3 eval/baseline.py` | [baseline-v2.json](eval/results/baseline-v2.json) |

Measured on an AMD Ryzen 5 7530U (12 CPUs), Linux 7.0, Ubuntu 24.04.

## License

pctsched is released under the [MIT License](LICENSE). The benchmark programs
under `bench/sctbench/` are third-party code under their own licences; see
[THIRD_PARTY.md](THIRD_PARTY.md).
