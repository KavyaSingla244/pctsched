# Real-application bugs: pctsched vs rr --chaos at equal time (2026-12-18)

Tables: [realapps-tables.md](realapps-tables.md). Data: `realapps-data/` (one
outcome character and end time per run). Log: `realapps.log`. Driver:
`eval/realapps.py`; root task `scripts/run_root.sh realapps`.

## Setup

- **Programs:** SCTBench's real-application bugs, unmodified sources
  (bench/sctbench/real): **aget** (download accelerator; the progress log races
  the download threads, assert at Resume.c:102), **pbzip2 0.9.4** (parallel bzip2;
  main deletes the work queue while a consumer still locks its mutex, SIGSEGV),
  **StringBuffer** (JDK 1.4 `append` atomicity violation, C++ port), **SafeStack**
  (lock-free stack), **qsort_mt** (multithreaded quicksort, result check), and
  **bzip2smp** as a bug-free control. RADBench (Mozilla bugs) was left out: its
  files are under an Intel-confidential research licence.
- **Equal time, not equal runs:** each tool got the same wall-clock budget per
  program: 2 min (pbzip2 5 min, its runs take ~1 s; bzip2smp 30 s).
- **Tools:** Linux default, Linux + stress-ng, rr 5.7 `record --chaos`, pctsched
  PCT d=2, d=3 (one CPU), d=3 on 2 CPUs.
- rr's AMD Zen workaround (SpecLockMap off) was attempted at the user's request but
  "does not stick" under this kernel's lockdown, so rr ran without it, as in
  Phase 7. rr reported no errors in any run.

## Results

| program | Linux | + stress-ng | rr --chaos | pctsched d=3 | pctsched 2 CPUs |
|---|---|---|---|---|---|
| **pbzip2** | 0/302 | 0/1902 | 0/397 | **28/528 (5.3%), first at 4.6 s** | 0/285 |
| **StringBuffer** | 0.76%, first 2.2 s | 1.1%, 0.7 s | 26%, 0.3 s | **51%, 0.04 s** | 12%, 0.1 s |
| **aget** | **4.7%, 0.3 s** | 0.025%, 37 s | 0/683 | 1/14137, 14 s | 1.0%, 1.6 s |
| **qsort_mt** | 0.01%, 31 s | **0.31%, 1.3 s** | 0/683 | 1/17400, 59 s | 0.047%, 12 s |
| **SafeStack** | 0 | 0 | 0 | 0 | 0 |
| bzip2smp (no bug) | 0 | 0 | 0 | 0 | 0 |
| **bugs found (of 5)** | 3 | 3 | **1** | **4** | 3 |

(pctsched d=2: like d=3 but missed aget; pbzip2 23/467, StringBuffer 49%.)

## What it shows

1. **pctsched is the only tool that found the pbzip2 bug**: 28 crashes in 5 min
   at d=3 (23 at d=2), first after 4.6 s; Linux, stress-ng and rr: 0 in 300–1900
   runs each. Every crash is a consumer thread faulting in `pthread_mutex_lock`
   on a small invalid pointer (fault address 0x10): the documented bug (main
   deletes the queue's mutex while a consumer still uses it). This is an ordering
   bug between whole thread bodies, which single-CPU PCT is built for.
2. **Against rr at equal time pctsched finds 4 bugs to rr's 1.** On StringBuffer,
   the one bug rr finds, pctsched's per-run rate is ~2× rr's (51% vs 26%) and it
   runs ~30× more runs per second (≈130 vs 4–6), so ~60× more failures per minute.
3. **Not a clean sweep.** aget's race needs the progress-log thread to *overlap*
   a download thread's update: Linux's own scheduler (4.7%) and pctsched's 2-CPU
   mode (1.0%) find it; single-CPU PCT barely does (1 in 14k). qsort_mt is found
   best by stress-ng load (0.31%). SafeStack (a lock-free algorithm whose bug needs a
   switch between individual atomic instructions) was found by no tool. These match
   the Phase 7 finding: scheduler-level switch points are too coarse for
   instruction-level windows.
4. **No false alarms** on bzip2smp from any tool.

## Caveats

- One budget per cell (2–5 min), one machine; a "1 in 14k" result is luck-sized.
- pctsched's time includes loading the scheduler and calibration; rr's includes
  writing and deleting a trace per run.
- pctsched's crash report shows libc frames as raw offsets (`0x9fdc4 [build-id
  36332baa…]`); GDB resolves them to `pthread_mutex_lock` and `start_thread`. The
  symbolizer does not yet read the dynamic symbol table of stripped system
  libraries.
