# pctsched

[![ci](../../actions/workflows/ci.yml/badge.svg)](../../actions/workflows/ci.yml)

**Find concurrency bugs by taking over the Linux scheduler.**

Some bugs appear only when threads run in an unlucky order, so they pass every test
and then crash in production. pctsched forces those unlucky orders on any Linux
program, with no recompilation, and saves the failing schedule so you can replay it.
It is built for **ordering bugs**, where one thread's work lands before or between
another's: use before initialisation, use after free, lost wake-ups. These are the
bugs that data-race detectors such as ThreadSanitizer cannot see.

- Found a **use-after-free in the [nng](https://github.com/nanomsg/nng) messaging
  library itself**, exposed by running nng's own unit tests, with no existing report I
  could find: 12 of 130 runs, against 0 of 3,200 under normal Linux. ThreadSanitizer
  flagged nothing in 330 runs (see [Why not ThreadSanitizer?](#why-not-threadsanitizer)).
- Crashed **pbzip2** in 28 of 528 runs. Plain Linux, Linux under stress-ng, and
  `rr --chaos` never did, given the same time. (ThreadSanitizer's slowdown also
  makes it crash; see below.)
- **1.8× slowdown** in 2-CPU mode, against 22× for `rr --chaos`.

```text
$ sudo build/pctsched --runs 1000 --stop-on-failure --trace-dir traces -- ./order_violation
[run 2] crash (Segmentation fault)  seed=0x6e1acde931badc00 k=13 cps=[6,9] steps=5 threads=2
  bug #1 (new): crash SIGSEGV in worker
  SIGSEGV in thread 1 (tid 1118935), fault address 0x0
      worker+0x17 (order_violation.c:13) [order_violation]
      start_thread+0x384 (pthread_create.c:447) [libc.so.6]
      clone3+0x2c (clone3.S:78) [libc.so.6]
  trace: traces/run-000002-crash.pcttrace (30 events)
…
$ sudo build/pctsched --replay traces/run-000002-crash.pcttrace --runs 10
[pctsched] replay: 10/10 runs reproduced "crash SIGSEGV in worker"
```

The bug here is a use-before-initialisation in a two-thread program. Under Linux's
own scheduler it fired 0 times in 2,000 runs; under pctsched it fails in about
40 % of runs. The crash report names the faulting thread, its stack with source
lines, and the trace that replays the schedule.

## Quick start

**Requirements:** Linux ≥ 6.12 built with `CONFIG_SCHED_CLASS_EXT=y`, clang,
libbpf ≥ 1.3, bpftool, cmake ≥ 3.20, a C++20 compiler, and gdb for core
capture. Loading a scheduler needs root, and no other sched_ext scheduler may be
loaded (Linux runs one at a time). `scripts/check_env.sh` checks all of this.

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

Build the program under test with `-g -fno-omit-frame-pointer`. `-g` gives source
lines in crash and hang reports, which otherwise show function names and offsets
only. Frame pointers keep crash stacks complete: most distributions compile without
them, and pctsched's stack capture walks them. `build/pctsched --help` lists every option (depth, step source, seeds,
timeouts, JSON output). The target may be a wrapper script: frames in the
programs it `exec`s and in system libraries are still symbolized.

Without a sched_ext kernel you can still build and test everything that does
not load BPF: `cmake -S . -B build -DPCT_BUILD_BPF=OFF` (this is what CI runs).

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
   1/(n·k^(d−1)) per run (n threads, k steps), *assuming the scheduler can switch
   between any two conflicting accesses*. Here it cannot always: steps are syscalls, thread
   creation, and overflows of a hardware **instruction counter** on each target CPU
   (every 1000 user-mode instructions; overflows while some other program runs on
   that CPU are ignored). A per-thread counter (`--instr-scope thread`) is an
   option, but found fewer bugs at 10 µs windows. Steps are this coarse because
   sched_ext cannot preempt at arbitrary instructions. **With `--cpus 2` the guarantee does not hold at all.**
   PCT's proof assumes one thread runs at a time, and on two CPUs the two
   highest-priority threads run truly in parallel. That makes runs nondeterministic
   and replay best-effort. The 2-CPU mode deliberately trades the bound for the
   overlap that one CPU cannot create; it is a heuristic, measured empirically.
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

## Results

| setup | real-app bugs (of 5) | hard benchmark bugs (of 23) | slowdown |
|---|---|---|---|
| Linux | 3 | 7 | 1× |
| Linux + stress-ng on every CPU | 3 | **16** | 4.2× |
| `rr --chaos` | 1 | 3 | 22× |
| pctsched, 1 CPU | **4**, incl. pbzip2 | 3 | 2.2× |
| pctsched, 2 CPUs | 3 | 11 | **1.8×** |
| ThreadSanitizer, 30 runs (*reports*, not failures) | 4 | 15 | ~37× |

- **What pctsched is for: ordering bugs.** These are bugs where one thread's work
  must happen before, or between, another's: use before initialisation, free while
  another thread still uses the object, or a lost wake-up. Of Linux, stress-ng and
  rr, only pctsched crashed pbzip2. It also hit a textbook order violation in 41 % of runs, against 0 under
  Linux and 0.3 % under stress-ng.
- **What it is not for: races inside a few instructions.** Most of the 23 "hard"
  benchmark bugs need a preemption between two adjacent statements, and a scheduler
  can switch threads only at its own scheduling points. There pctsched loses, and
  plainly. Single-CPU mode finds 3, *fewer than plain Linux's 7*, because running on
  one CPU removes the parallel overlap those bugs need. Linux under stress-ng finds the
  most (16), ahead of 2-CPU pctsched (11). For these bugs, use stress-ng or
  ThreadSanitizer (see [Limitations](#limitations)).
- **The 4 of 5 is generous:** two of the four (aget and qsort_mt) were single hits,
  in 14,137 and 17,400 runs, which a repeat run could miss.
- **False alarms:** pctsched reports only real failures (crash, failed check or hang),
  and raised none on any of the 27 bug-free programs. ThreadSanitizer reported races
  or potential deadlocks in 10 of them.
- **ThreadSanitizer counts differently:** its row counts runs with a relevant
  report, not failures, and qsort_mt's race is not confirmed to be the known bug.

"Real-app bugs" are five known bugs from the
[SCTBench](https://github.com/mc-imperial/sctbench) suite, with equal wall-clock
time for each tool. The "hard benchmark bugs" are the 23 SCTBench and corpus bugs
that plain Linux rarely or never triggers. Slowdown is the geometric mean per run,
setup included. Per-program tables are in [docs/report.md](docs/report.md#46-real-applications-versus-rr-evalresultsrealappsmd)
and [eval/results/](eval/results/).

### Why not ThreadSanitizer?

ThreadSanitizer (TSan) answers a different question: it reports a **data race** when
two unsynchronised accesses happen, without needing the unlucky order. On the
same targets ([eval/results/tsan.md](eval/results/tsan.md)):

- **TSan is better at data races.** It reported 15 of the 23 hard bugs in every one of
  its 30 runs, more than any pctsched mode.
- **It is blind to bugs between properly synchronised accesses:** ordering,
  atomicity and object-lifetime bugs, and bugs on atomics. It missed 8 hard bugs, and
  pctsched finds 7 of them. Together they found 22 of 23.
- **The nng use-after-free is that kind of bug.** The free and the later use are
  ordered by a lock and a reference count, so there is no race to report. TSan
  flagged nothing in 330 runs of the unmodified test. It reports the bug only when a
  widened window forces the order (29 of 30).
- **TSan warns on programs that work.** It reported races or potential deadlocks in
  10 of 27 bug-free programs, while pctsched raised no false alarms. It also costs
  ~37× per run.

So the two are complementary, not rivals: run TSan for races, and pctsched to
*produce* failures TSan cannot see, with a schedule you can replay. TSan's slowdown
also shifts timing: under it pbzip2 crashes, and StringBuffer fails its check, in
every run.

### Bug hunt on current open-source code

pctsched ran on the current default branches of five C projects, all built with
AddressSanitizer:

* nng, 25 test binaries
* libevent, 6 threading tests
* pigz
* [C-Thread-Pool](https://github.com/Pithikos/C-Thread-Pool)
* [mbrossard/threadpool](https://github.com/mbrossard/threadpool)

It found a heap-use-after-free in the nng library code, not in a test: nng's own unit
test `pipe_test` ("pipe reject" case) is what exposed it, at nng `main`
[a19fd17](https://github.com/nanomsg/nng/commit/a19fd17) (2026-12-11). The cause is
confirmed with a widened-window reproduction, and a 9-line fix is tested. Details
will be published once the maintainers have triaged it.

**Upstream status:** reported privately to the nng maintainers on 2026-12-26
(GitHub security advisory, in triage).

The hunt also exposed a bug in pctsched itself. Its starvation guard could let a
low-priority thread starve until the kernel's sched_ext watchdog ejected the
scheduler. It is now fixed, with a regression test.

## Limitations

- **Switch points are coarse.** A BPF scheduler switches threads at syscalls,
  wake-ups, timer ticks and counter overflows, with ~3 µs kick latency. Bugs
  whose window is a few instructions (most SCTBench bugs, SafeStack) are rarely
  hit on one CPU; `--cpus 2` and plain stress-ng do better there. In the bug
  hunt, pctsched never triggered a known two-instruction use-after-free in
  C-Thread-Pool (0 in ~76 000 runs).
- **Replay is schedule replay, not full record/replay.** Inputs, time and
  signals are not recorded, so a run that depends on them may not reproduce
  (rr records them, at ~20× the cost).
- **No failure is not a proof.** PCT's guarantee is probabilistic and assumes
  the bug's depth is at most d.
- **Crash stacks use frame pointers.** A crash in a function's first
  instructions, before it sets up its frame, loses the caller's frame.
- Needs root and a sched_ext kernel; tested on x86-64 only.

## Prior work, and what is new here

- **PCT** (Burckhardt et al., Microsoft Research, ASPLOS 2010) is the algorithm.
  pctsched did not invent it; it adapts PCT to a real kernel scheduler. The
  multicore follow-up (PPCT, PLDI 2012, used in Microsoft's Cuzz) controls the
  program through binary instrumentation instead.
- **SECT** (Xu et al., USENIX Security 2026) also builds controlled concurrency
  testing on sched_ext, but for the **Linux kernel**, inside a kernel fuzzer.
- **scx_chaos** (Meta, Linux Plumbers 2025) is a sched_ext scheduler that schedules
  badly on purpose (random delays, slowed CPUs) to amplify races. It runs no
  exploration algorithm and records no schedule to replay.
- **rr --chaos** randomises scheduling inside a record/replay debugger; it is
  compared here directly.

What pctsched adds:
- PCT for **unmodified user-space programs**, run from the kernel scheduler with no
  instrumentation;
- crash, hang and deadlock oracles with symbolized stacks;
- a recorded schedule for every failure, with seed replay into GDB;
- an equal-time evaluation against Linux, stress-ng, rr and ThreadSanitizer,
  including the cases where pctsched loses.

Full citations are in [docs/report.md](docs/report.md#6-related-work).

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
| `docs/upstream/` | bug reports drafted for the projects whose bugs pctsched found |
| `eval/` | experiment drivers; `eval/results/` holds every table with its raw data and log |
| `tests/` | unit tests: trace round trip, Perfetto export, symbolizer, hang inspection, launcher |
| `scripts/` | environment check, root-step runner, demo |

## Reproducing the evaluation

| experiment | command | results |
|---|---|---|
| bug hunt on open-source code | build the targets at the commits in wild.md (ASan), `python3 eval/wild.py setup`, then `sudo scripts/run_root.sh wild` | [wild.md](eval/results/wild.md) |
| starvation-guard fix | `sudo scripts/run_root.sh stall-check` | [wild.md](eval/results/wild.md#pctsched-defects-this-hunt-exposed) |
| ThreadSanitizer, same targets | build `build-tsan` (see `eval/tsan.py`), then `python3 eval/tsan.py run` (no root) | [tsan.md](eval/results/tsan.md) |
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
