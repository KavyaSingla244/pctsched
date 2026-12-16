# Phase 5 results (2026-12-16)

Raw log: phase5.log. Depth 3, seed 1. "thread" = per-thread instruction
counters (new default), "cpu" = one counter for the target CPU (Phase 4),
"timer" = 20 us timer steps.

## Reproduction: 10 failing + 10 passing seeds, each rerun 20 times

| benchmark | steps | found | failing seed fails the same way | passing seed passes again |
|---|---|---|---|---|
| order_violation | thread | 36.6% | 200/200 (100.0%) | 199/200 (99.5%) |
| order_violation | cpu | 38.0% | 199/200 (99.5%) | 200/200 (100.0%) |
| order_violation | timer | 42.0% | 190/200 (95.0%) | 179/200 (89.5%) |
| window_race 10 us | thread | 45.3% | 156/200 (78.0%) | 101/200 (50.5%) |
| window_race 10 us | cpu | 64.0% | 178/200 (89.0%) | 129/200 (64.5%) |
| window_race 10 us | timer | 45.3% | 193/200 (96.5%) | 200/200 (100.0%) |

Every rerun of a failing seed either failed with the same signature or
passed: no run ever failed differently. order_violation, whose code takes
the same path every time, reproduces 95-100% under all three step sources.
window_race spins on the clock inside its window, so how many instructions
it executes there depends on timing; its reruns are coin flips for some
seeds. Each configuration samples different seeds (its own first 10
failures), so the 78% vs 89% reproduction gap between thread and cpu is
within per-seed variation. Detection is not: at 10 us the per-thread counter
found the bug in 45% of runs against 64% for the CPU-wide counter (300 runs
each), and equal at 1 us. The CPU-wide counter is therefore the default again;
`--instr-scope thread` remains.

Detection at a 1 us window (300 runs): thread 58.3%, cpu 59.0%, timer 12.7%.

## Replay from trace files

| trace | replays reproducing the signature |
|---|---|
| order_violation run 4 (`crash SIGSEGV in worker`) | 20/20 |
| window_race 10 us run 1 (`crash SIGABRT in main < _start`) | 14/20 |

## Core capture (`--core-dir`) opened in GDB

- order_violation: worker stopped at `order_violation.c:13` (the NULL cfg
  read), main in `pthread_join` (`order_violation.c:24`).
- window_race: `abort()` from `main` at `window_race.c:53`.
- deadlock (hang_targets): thread A in `pthread_mutex_lock(<lock_b>)` at
  `hang_targets.c:26`, thread B in `pthread_mutex_lock(<lock_a>)` at line 33,
  main in `pthread_join`.

Fixed after this run: calibration runs also wrote cores (6 deadlock cores
for one requested run); capture and cores are now off during calibration and
reproduction reruns. The core hint now names the crashed thread's LWP, since
GDB selects thread 1 by default.
