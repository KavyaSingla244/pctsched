# Phase 6 results: multi-core mode (2026-12-16)

Raw log: phase6.log. Depth 3, instruction steps, seed 1 unless noted.
Window-sweep chart with every scheduler: window-sweep-multicore.svg
(table: window-sweep-multicore.md).

## Single-CPU regression

order_violation 36.6% (phase 5: 36.6%), window_race 10 us 65.3% (64.0%):
unchanged.

## Race-window sweep on 2 CPUs (300 runs per cell)

| window | Linux default (unpinned) | Linux default, one CPU | PCT on 2 CPUs | FIFO on 2 CPUs |
|---|---|---|---|---|
| ~1 ns | 0.0% (0/300) | 0.0% (0/300) | 0.3% (1/300) | 0.0% (0/300) |
| 100 ns | 8.3% (25/300) | 0.3% (1/300) | 89.7% (269/300) | 2.7% (8/300) |
| 300 ns | 28.3% (85/300) | 0.0% (0/300) | 98.7% (296/300) | 52.7% (158/300) |
| 1 µs | 93.7% (281/300) | 0.3% (1/300) | 100.0% (300/300) | 99.0% (297/300) |
| 3 µs | 100.0% (300/300) | 1.0% (3/300) | 99.7% (299/300) | 100.0% (300/300) |
| 10 µs | 99.7% (299/300) | 3.3% (10/300) | 100.0% (300/300) | 100.0% (300/300) |
| 30 µs | 99.7% (299/300) | 33.3% (100/300) | - | - |
| 100 µs | 100.0% (300/300) | 100.0% (300/300) | 100.0% (300/300) | 100.0% (300/300) |

PCT on 2 CPUs finds a 100 ns window in 90% of runs, against 35% for
single-CPU PCT and 8% for Linux's default scheduler; plain FIFO on the same
2 CPUs finds 3%. Parallelism alone (FIFO) only helps from ~300 ns up, like the
default scheduler; PCT's priorities make the two threads' loops overlap.

## Benchmarks on 2 and 4 CPUs (500 runs each)

| benchmark | 1 CPU (phase 4/5) | 2 CPUs | 4 CPUs |
|---|---|---|---|
| lost_update | 0% | 0.4% (2) | 0% |
| toctou | 0% | 0% | 0% |
| order_violation | 36.6% | **0.2%** | 0.2% |
| double_free | 0% | 0.2% (1) | 0% |
| abba_deadlock | 0% | 0% | 0% |
| lost_wakeup | 0% | 0% | 0% |
| spin_wait, contended_mutex (controls) | 0 | 0 | 0 |

order_violation collapses on 2 CPUs: with two threads and two CPUs both
always run, so no priority can hold `main` back while the worker reads
`cfg`. PCT's priorities only order threads that compete for a CPU. The two
modes find different bugs: one CPU for ordering bugs, several CPUs for
overlap (data-race) bugs. A campaign should split its runs between them.

About half of all thread starts overlapped another target CPU (e.g. 4.4 of
8.5 per run for lost_update on 2 CPUs).

Supervisor on 2 CPUs: hang_targets deadlock classified as a deadlock, 3/3.

Three runs out of ~9,000 each missed one trace event (`lost=1`; 2- and 4-CPU
runs only). Likely an event submitted on another CPU after the final drain;
not yet investigated.
