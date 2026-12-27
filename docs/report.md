# pctsched: probabilistic concurrency testing in the Linux scheduler

*Project report, December 2026.* Code, data and raw logs: this repository
(`eval/results/` holds every table quoted here, with its log).

## Abstract

pctsched is a concurrency-testing tool that runs an unmodified multithreaded
Linux program under a custom kernel scheduler written with **sched_ext** (BPF).
It adapts **PCT** (Probabilistic Concurrency Testing): each run gives the
program's threads random priorities, pins them to one CPU so exactly one runs at
a time, and lowers the running thread's priority at d−1 random "change points".
Around it sit a flight recorder (every scheduling decision through a BPF ring
buffer), a supervisor that classifies crashes and hangs (deadlock cycles from
mutex owners, symbolized stacks), seeded replay with core capture for GDB, and a
multi-CPU mode.

On our own bug corpus, the 53-program SCTBench *concurrent-software*
suite and five real-application bugs (where, given equal time, it found 4
against rr --chaos's 1, and was the only tool in that equal-time comparison to crash pbzip2),
pctsched finds ordering bugs far faster than Linux's scheduler (an order
violation in 41% of runs versus 0 in 2000), reproduces failures from their seed
60–100% of the time, and adds only 5–20% to a run's own time. But most SCTBench
bugs need a thread switch *between two adjacent statements*, and the points at
which a BPF scheduler can switch threads (syscalls, thread creation, a hardware
instruction counter, a ~3 µs kick latency) are far coarser. On those bugs
single-CPU PCT is beaten by simply loading every CPU with `stress-ng`
(16 of 23 hard bugs found versus 3–4). Running PCT on two CPUs recovers much of
the gap (11/23) and finds 100 ns race windows in 90% of runs. The main lesson is
that the *step granularity*, not the priority algorithm, decides what a
scheduler-based tester can find.

## 1. Motivation

Concurrency bugs depend on thread interleavings that a normal scheduler almost
never produces. In our corpus the default Linux scheduler (EEVDF) hit most bugs
in 0–0.4% of runs; an order violation that crashes whenever a new thread runs
before its creator finishes one assignment was never seen in 2000 runs.
Systematic testers (CHESS [1]) and PCT [2] control the interleaving, but
usually through binary instrumentation or a user-space runtime. sched_ext
(merged in Linux 6.12) lets a BPF program *be* the scheduler for chosen tasks,
so the interleaving can be controlled from the kernel with no change to the
program, its build, or its libraries.

**PCT in one paragraph.** With n threads and k scheduling steps, PCT assigns
the threads distinct random priorities, always runs the highest-priority
runnable thread, and picks d−1 random steps at which the running thread drops
below all others. A bug of *depth* d (needing d ordering constraints) is then
found in each run with probability at least 1/(n·k^(d−1)) [2]. That bound
assumes steps are every instruction that touches shared state; section 5
explains why it does not hold here.

## 2. Design

```
 target program (unmodified)                  pctsched (user space, C++)
   threads ─ SCHED_EXT policy ─┐         ┌── launcher: fork, pin, ASLR off, timeout
                               ▼         │   supervisor: crash / hang classification
   ┌──────────── kernel ──────────────┐  │   symbolizer, replay, core capture (ptrace + gcore)
   │ pct.bpf.c  (sched_ext struct_ops)│  │
   │  priorities, change points,      │◄─┤ config (.rodata), per-run seeds
   │  starvation guard, step counting │  │
   │  ring buffer of sched events ────┼─►│ flight recorder → .pcttrace → pcttrace / Perfetto
   │ perf_event prog: instr. overflow │  │
   │ tp: sys_enter/exit, signal_deliver│ │
   └──────────────────────────────────┘  └──
```

- **Scheduling.** A partial-switch sched_ext scheduler: only the target's
  threads (policy `SCHED_EXT`) are scheduled by BPF; everything else stays on
  EEVDF. Target threads go into one priority-ordered queue (a vtime DSQ) and run
  on one target CPU. Logical thread IDs are assigned in creation order so a seed
  means the same thing across runs.
- **PCT steps.** A step is any point where a change point may fire: a syscall
  entry, a thread creation (for the creating thread), and, after the PMU spike
  (section 4), every P = 1000 user-mode instructions retired on a target CPU. One
  hardware counter per target CPU (the default; `--instr-scope thread` gives each
  thread its own, which found less at 10 µs, see phase5.md) runs a BPF program on
  overflow. The program ignores overflows while a non-target task is running, and
  otherwise takes a step and can kick the CPU. Steps are
  counted only while two or more target threads exist. k is calibrated from a few
  runs.
- **Starvation guard.** Demotes the runner to the lowest priority when it has kept
  the CPU 20 ms while others wait (a spin-waiting hog), or when any queued thread has
  waited 20 ms (aging; a tick-time walk of the DSQ). Aging covers threads that take
  turns in short bursts and would otherwise starve a low-priority thread until the
  sched_ext watchdog ejects the scheduler. The bug hunt hit that case three times
  (`eval/results/wild.md`).
- **Flight recorder.** CREATE / RUNNING / STOPPING / WAKEUP / BLOCK / futex /
  priority events with a global sequence number; lost-event detection per run.
  Traces are versioned binary files; `pcttrace` prints the schedule and exports
  Chrome-trace JSON for ui.perfetto.dev.
- **Supervisor.** Crashes: a `signal_deliver` BPF program records the user
  stack with build IDs, symbolized to function and line. Hangs: when every
  thread sits in an untimed futex wait for 50 ms, pctsched reads each thread's
  syscall and stack (ptrace + frame-pointer walk) and builds a wait-for graph
  from glibc mutex owners and join targets, giving *deadlock*, *all-blocked*,
  *spinning* or *slow*. Failures are bucketed by a signature.
- **Replay.** A failing run's trace stores its seed, priorities and change
  points; `--replay` reruns it, and `--core-dir` stops the program at the
  crash (or hang) under ptrace and writes a core file for GDB.
- **Multi-core mode** (`--cpus N`). N CPUs pull from the same priority queue,
  so the N highest-priority threads run in parallel; a waking thread preempts
  the lowest-priority one.

## 3. Implementation

About 7,000 lines: BPF C (scheduler, tracepoints, perf_event program), C++20
user space on plain libbpf 1.3 (no skeletons: the system libbpf predates the
installed bpftool), and Python evaluation scripts. Built and run on Ubuntu 24.04
with Linux 7.0, an AMD Ryzen 5 7530U (12 CPUs). Notable constraints:

- The BPF verifier forced small, bounded logic: no 32-bit cmpxchg, per-CPU
  arrays for per-slot state, randomness from per-run xorshift seeds.
- Overflow interrupts arrive in NMI context, where ring-buffer reservations
  may fail; NMI events go to a separate ring and are merged by sequence number.
- A partial-switch scheduler sits *below* EEVDF, so unrelated tasks on the
  target CPU can delay target threads; this is noise, not loss of control
  (0 wrong-CPU placements in 4,103 threads under stress-ng; 0 lost trace events in
  94,130).
- Two measurement bugs cost us and are worth recording: `assert()` oracles were
  compiled out by the release build's `NDEBUG` (bug programs now call `abort()`
  and build with `-UNDEBUG`), and Ubuntu's apport crash handler added ~1 s per
  crash until targets ran with a 1-byte core limit.

## 4. Evaluation

All numbers are failure rates per run unless stated; confidence intervals and
per-program tables are in the linked result files.

### 4.1 Race-window sweep (eval/results/window-sweep.md, phase6.md)

A two-thread lost update whose load and store are separated by an adjustable
busy-wait, 300 runs per cell:

| window | Linux default | Linux, 1 CPU | PCT, timer steps | PCT, instruction steps | PCT, 2 CPUs | FIFO, 2 CPUs |
|---|---|---|---|---|---|---|
| ~1 ns | 0% | 0% | 0% | 0% | 0.3% | 0% |
| 100 ns | 8% | 0.3% | 4% | 35% | **90%** | 3% |
| 300 ns | 28% | 0% | 6% | 49% | **99%** | 53% |
| 1 µs | 94% | 0.3% | 16% | 57% | 100% | 99% |
| 10 µs | 100% | 3% | 46% | 61% | 100% | 100% |
| 100 µs | 100% | 100% | 70% | 47% | 100% | 100% |

On one CPU, instruction-count steps beat timer steps by up to 9× below 1 µs, but
neither reaches the ~1 ns window of a real `counter++` race. The PMU spike
explains why: overflow counts are exact, but the kick that preempts the thread
takes ~3 µs to land. Two CPUs with PCT priorities find even 100 ns windows 90% of
the time; two CPUs *without* priorities (FIFO) do not, so the priorities matter.

### 4.2 SCTBench and our corpus (eval/results/phase7.md)

35 programs with a known bug; 12 are *easy* (Linux's scheduler hits them in
≥ 50% of runs, mostly 100%) and every tool finds them. On the 23 *hard* ones
(2000 native / 300 rr / 1000 pctsched runs each):

| tool | hard bugs found | where it shines |
|---|---|---|
| Linux default | 7 | (all at ≤ 0.4%) |
| Linux default + `stress-ng` load | **16** | queue, stack, circular_buffer 8–11%; lost_update, toctou ~5% |
| rr record --chaos | 3 | order_violation 32%, at ~20× pctsched's cost per run |
| pctsched FIFO (no exploration) | 0 | – |
| pctsched random priorities (d=1) | 1 | order_violation 48% |
| pctsched PCT d=2 | 4 | token_ring 10% (stress-ng: 0.2%) |
| pctsched PCT d=3 | 3 | order_violation 41% (stress-ng: 0.3%) |
| pctsched PCT d=3, 2 CPUs | 11 | broad, but 0.1–0.8% per run |

Six hard bugs (bluetooth_driver, reorder_4/10/20, twostage_100, wronglock) were
found by no tool. Most hard SCTBench bugs are a few-instruction window inside one
thread (for example `a = 1; b = -1;` read by a checker in between): busy CPUs
preempt there by accident often enough, and single-CPU PCT cannot preempt there
at all. PCT wins where the bug is an *ordering between thread bodies*
(order_violation, token_ring, account): its per-run rate there is 8× (account),
50× (token_ring) and 140× (order_violation) stress-ng's, and on order_violation
it reaches the bug in ~10 ms against rr's ~250 ms.

### 4.3 Depth, reproduction, false alarms

- **Depth sweep:** FIFO 0/23, d=1 1/23, d=2 4/23, d=3 3/23. With 2–4 threads
  and coarse steps, d=2 was as good as or better than d=3.
- **Reproduction** (rerun a seed 10–20×): failing seeds fail the same way
  60–100% of the time (order_violation 97%, token_ring 82%, account 60%;
  100% for always-failing programs); passing seeds pass again 90–100%; a rerun
  never produced a *different* failure. Replaying from a trace file reproduced
  order_violation 20/20 and a 10 µs window race 14/20. Replay is not
  deterministic: steps come from timing-dependent hardware events.
- **False alarms:** none from pctsched in ~21,000 runs of bug-free programs (none from the
  native runs either; rr crashed one bug-free program once in 50 runs, likely rr's
  known unreliability on Zen CPUs).

### 4.4 Supervisor (eval/results/phase4.md)

On purpose-built hangs, all verdicts were correct: an ABBA deadlock was reported
as a 2-cycle naming both locks, a lost wakeup as all-blocked, a spinning and a
sleeping program as spinning and slow; the two futex cases were detected after
50 ms instead of the timeout. Every order_violation crash landed in one bucket
with the stack `worker+0x17 (order_violation.c:13)`, and captured cores showed
the same frame in GDB.

### 4.5 Overhead (eval/results/overhead.md)

Measured with every tool interleaved on the same 8 bug-free programs (an
earlier, non-interleaved measurement was confounded by a CPU power-state change):

| tool | per run, setup included (geomean) | inside the run only |
|---|---|---|
| stress-ng load | 4.2× | – |
| rr --chaos | 22× | – |
| pctsched PCT d=3 | 2.2× | 1.20× |
| pctsched 2 CPUs | 1.8× | 1.15× |

pctsched's setup (loading the scheduler, calibration) is ~150 ms per campaign;
over a 1000-run campaign that is 0.15 ms per run. Busy-waiting programs are the
exception: 5× slower on one CPU, where the spinner holds the CPU until the
starvation guard demotes it (no penalty on two CPUs).

### 4.6 Real applications versus rr (eval/results/realapps.md)

Five real-application bugs from SCTBench (aget, pbzip2 0.9.4, the JDK 1.4
StringBuffer port, SafeStack, qsort_mt) and a bug-free control (bzip2smp), each
tool given the same wall-clock budget per program (2 min; pbzip2 5 min):

| tool | bugs found (of 5) | notes |
|---|---|---|
| pctsched PCT d=3 | **4** | the only one of these tools to crash pbzip2 (28 crashes, first after 4.6 s); under ThreadSanitizer's slowdown it crashes in every run (section 4.7) |
| pctsched 2 CPUs | 3 | best pctsched mode on aget (1.0%) |
| Linux default | 3 | best on aget (4.7%) |
| Linux + stress-ng | 3 | best on qsort_mt (0.31%) |
| rr --chaos | 1 | StringBuffer 26% per run, ~5 runs/s |

On StringBuffer pctsched fails 51% of runs at ~130 runs/s, against rr's 26% at
~5 runs/s. No tool found SafeStack (an instruction-level lock-free race) and
none raised a false alarm on bzip2smp.

Per program (failures / runs, or failure rate):

| program (known bug) | Linux | Linux + stress-ng | rr --chaos | **pctsched** | pctsched, 2 CPUs |
|---|---|---|---|---|---|
| **pbzip2 0.9.4**: queue freed while a consumer still uses its mutex | 0 / 302 | 0 / 1902 | 0 / 397 | **28 / 528, first after 4.6 s** | 0 / 285 |
| **StringBuffer** (JDK 1.4 port): atomicity violation in `append` | 0.8 % | 1.1 % | 26 % | **51 %** | 12 % |
| **aget**: progress log races the download threads | **4.7 %** | 0.03 % | 0 / 683 | 1 / 14 137 | 1.0 % |
| **qsort_mt**: race between sorting threads | 0.01 % | **0.31 %** | 0 / 683 | 1 / 17 400 | 0.05 % |
| **SafeStack**: lock-free stack | 0 | 0 | 0 | 0 | 0 |
| bzip2smp (no known bug) | 0 | 0 | 0 | 0 | 0 |
| **bugs found** | 3 / 5 | 3 / 5 | 1 / 5 | **4 / 5** | 3 / 5 |


### 4.7 ThreadSanitizer (eval/results/tsan.md)

Every target was built with `-fsanitize=thread` and run 30 times natively
(`setarch -R`; without it TSan aborts at start-up on this kernel).

* **Hard bugs:** TSan gave a relevant report (a data race, lock-order inversion or
  use-after-free, not a thread-leak warning) on 15 of the 23, in all 30 runs each.
  That is more than any pctsched mode (3 on 1 CPU, 11 on 2 CPUs) and close to
  stress-ng's 16.
* **What TSan misses:** 8 bugs, which are ordering, atomicity and lifetime bugs
  between synchronised accesses, or bugs on atomics. pctsched finds 7 of them, and
  the two together find 22 of 23.
* **False alarms:** TSan reported races or potential deadlocks on 10 of 27
  bug-free programs; pctsched raised none.
* **Real apps:** TSan reported aget, pbzip2 and qsort_mt (qsort_mt's race is not
  confirmed to be the known bug). Its slowdown makes pbzip2 crash and StringBuffer
  fail in every run.
* **nng:** 0 reports in 330 runs of the unmodified test; the free and the use are
  synchronised, so there is no race. TSan reports the use-after-free only once a
  widened window forces it (29 of 30).
* **Cost:** about 37× per run (rough, from this harness).

## 5. Limitations and threats to validity

- **No PCT guarantee.** PCT's bound needs a step at every shared-memory access.
  Ours are syscalls, thread creations and every 1000 user instructions, with a
  ~3 µs delay before a change point takes effect, so windows shorter than a few
  microseconds are hit only by luck. Multi-core mode has no bound either.
- **Not deterministic.** Replay reruns the same seed, but which instruction a
  counter overflow lands on depends on timing; reproduction is 60–100%, not 100%.
- **Machine noise.** Other tasks on the target CPU (EEVDF ranks above sched_ext)
  can perturb runs; per-run timings varied 2× with the laptop's power state, which
  is why overhead was re-measured with interleaving.
- **One machine, small programs.** SCTBench's concurrent-software set consists of
  small kernels; results on large programs may differ. rr warns it is not fully
  reliable on Zen CPUs without a firmware workaround, which may understate rr.
- **Split evaluation.** The Phase 7 campaign ran in two sessions on two kernel
  builds (7.0.0-34 and -44) after a suspend interrupted it; interrupted cells were
  detected and rerun, and each cell records its kernel.
- **Low rates are uncertain.** One failure in 1000–2000 runs has a 95% interval of
  about 0.01–0.5%; "bugs found" counts at such rates would move with more runs.

## 6. Related work

CHESS [1] systematically explores preemption-bounded schedules of instrumented
programs. PCT [2] introduced the randomized priority scheme we adapt; PPCT/Cuzz
[3] extended it to run on multicore hardware via binary instrumentation. rr's
chaos mode [4] randomizes scheduling in a recording debugger, and we compare
against it directly. SCTBench [5] collected the benchmarks we use and compared
systematic and randomized controlled schedulers on them. Fray [6] brings
controlled concurrency testing to the JVM. Two systems also build on sched_ext. SECT [7] (first posted as LACE) uses a
sched_ext scheduler to serialise and explore interleavings of the *Linux kernel*
inside a kernel fuzzer. scx_chaos [8] is a sched_ext scheduler that schedules badly
on purpose (random delays, lowered CPU frequency, mutex inversion) to amplify races
in any workload, with no exploration algorithm or replay. pctsched differs from
both in its target and method. It applies PCT to *unmodified user-space programs*,
with crash and hang oracles, a recorded schedule per failure and seed replay, and an
equal-time comparison with rr, stress-ng and ThreadSanitizer. Compared with CHESS,
PPCT and Fray, control lives in the kernel scheduler, with no instrumentation of the
target, at the price of coarse, timing-dependent steps. ThreadSanitizer [9] is
complementary: it reports data races without needing the bad order, but not
ordering or object-lifetime bugs between properly synchronised accesses
(section 4.7).

## 7. Future work

- Finer steps: arm the counter per thread on *memory* events (e.g. retired
  loads/stores, or watchpoints on addresses a first run found shared) and handle
  skid, which would make both the PCT bound and replay realistic.
- Combine modes in one campaign: single-CPU PCT for ordering bugs, multi-core
  PCT for overlap bugs, chosen adaptively from which finds failures.
- Feed hang/crash signatures back to bias priorities toward the threads involved.

## 8. Reproducing

```bash
cmake -S . -B build && cmake --build build -j       # needs clang, libbpf, bpftool
sudo scripts/run_root.sh phase7                     # full evaluation (~1.5 h)
python3 eval/phase7.py report                       # tables + chart
sudo scripts/run_root.sh overhead                   # interleaved overhead (~6 min)
sudo scripts/demo.sh --pause                        # the live demo
```

## References

1. M. Musuvathi, S. Qadeer, T. Ball, G. Basler, P. A. Nainar, I. Neamtiu.
   *Finding and Reproducing Heisenbugs in Concurrent Programs.* OSDI 2008.
2. S. Burckhardt, P. Kothari, M. Musuvathi, S. Nagarakatte. *A Randomized
   Scheduler with Probabilistic Guarantees of Finding Bugs.* ASPLOS 2010.
3. S. Nagarakatte, S. Burckhardt, M. M. K. Martin, M. Musuvathi. *Multicore
   Acceleration of Priority-Based Schedulers for Concurrency Bug Detection.*
   PLDI 2012.
4. R. O'Callahan. *rr Chaos Mode*, 2016 (rr-project.org blog).
5. P. Thomson, A. F. Donaldson, A. Betts. *Concurrency Testing Using Controlled
   Schedulers: An Empirical Study.* ACM TOPC 2016 (PPoPP 2014).
6. A. Li, B. Kang, V. Vikram, I. Laybourn, S. Dharanikota, S. Tiwari,
   R. Padhye. *Fray: An Efficient General-Purpose Concurrency Testing Platform for
   the JVM.* OOPSLA 2025.
7. J. Xu, D. Wolff, X. Y. Han, J. Li, A. Roychoudhury. *Concurrency Fuzzing of
   the Linux Kernel with eBPF.* USENIX Security 2026 (arXiv 2504.21394, first
   titled *Concurrency Testing in the Linux Kernel via eBPF*).
8. J. Hillion. *scx_chaos.* Linux Plumbers Conference 2025.
9. K. Serebryany, T. Iskhodzhanov. *ThreadSanitizer: Data Race Detection in
   Practice.* WBIA 2009.
