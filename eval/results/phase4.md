# Phase 4 results (2026-12-16)

Supervisor checks, k-quantile comparison and every benchmark at the new
defaults (instruction steps every 1000 user instructions, depth 3, seed 1).
Raw log: phase4.log.

## Supervisor on deterministic failures (tests/hang_targets, 3 runs each)

| program | verdict | detected | signature |
|---|---|---|---|
| deadlock | deadlock (cycle of 2) | early (50 ms) | `deadlock take_a_then_b@lock_b take_b_then_a@lock_a` |
| lostwakeup | all-blocked | early (50 ms) | `all-blocked main@join wait_for_ready@ready_cond` |
| spin | spinning | timeout | `spinning main@join spin_forever@running` |
| sleep | slow | timeout | `slow main@join sleep_long@blocked` |

Crash capture: every order_violation crash lands in one bucket,
`crash SIGSEGV in worker`, with stack `worker+0x17 (order_violation.c:13)` and
fault address 0x0; window_race aborts bucket as `crash SIGABRT in main < _start`.
Saved traces carry the signature (`pcttrace info` prints `failure:`).

## k = quantile of recent step counts

| benchmark | q=0.5 (median) | q=1.0 (largest) | change points hit/run (0.5 vs 1.0) |
|---|---|---|---|
| window_race 10 us | 76.3% | 62.7% | 1.92 vs 1.53 |
| window_race 100 us | 56.3% | 74.3% | 1.46 vs 1.88 |
| order_violation | 36.6% | 36.2% | 1.44 vs 1.37 |

The two choices win at opposite window sizes, both by far more than
sampling noise at 300 runs. At 100 us, runs with change points were shorter
(789 steps vs. 1070), so a median taken over all runs did not even raise the
hit rate. Default stays at the largest (q=1.0); `--k-quantile` remains.

## Every benchmark at the defaults (q=0.5 for this table)

| experiment | runs | crash | hang | fail % | first fail | k | steps/run | timer | create | instr | starved | secs |
| 500x lost_update defaults | 500 | 0 | 0 | 0.0% | - | 28 | 24.5 | 0.0 | 2.0 | 5.0 | 0 | 0.9 |
| 500x toctou defaults | 500 | 0 | 0 | 0.0% | - | 28 | 24.1 | 0.0 | 2.0 | 4.6 | 0 | 0.9 |
| 500x order_violation defaults | 500 | 180 | 0 | 36.0% | 4 | 13 | 9.9 | 0.0 | 1.0 | 2.2 | 0 | 0.9 |
| 500x double_free defaults | 500 | 0 | 0 | 0.0% | - | 33 | 30.2 | 0.0 | 2.0 | 6.2 | 0 | 0.9 |
| 500x abba_deadlock defaults | 500 | 0 | 0 | 0.0% | - | 28 | 24.2 | 0.0 | 2.0 | 4.7 | 0 | 0.9 |
| 500x lost_wakeup defaults | 500 | 0 | 0 | 0.0% | - | 27 | 30.1 | 0.0 | 2.0 | 5.3 | 0 | 0.9 |
| 200x spin_wait defaults | 200 | 0 | 0 | 0.0% | - | 27 | 966.2 | 0.0 | 2.0 | 944.3 | 52 | 2.2 |
| 100x contended_mutex defaults | 100 | 0 | 0 | 0.0% | - | 276 | 290.5 | 0.0 | 4.0 | 27.7 | 0 | 2.4 |
