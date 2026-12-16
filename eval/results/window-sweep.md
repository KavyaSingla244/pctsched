# Race-window sweep (2026-12-16)

`build/bench/window_race <ns>`: lost_update with a user-mode spin of the given
length between the load and the store; 50 iterations per thread, 2 threads.
300 runs per cell. PCT rows: depth 3, seed 1; timer steps = 20 us mean timer;
instruction steps = one step per 1000 user instructions, timer off.
Default rows from `eval/window_sweep.py baseline` (no sched_ext). Chart:
`window-sweep.svg`.

| window | Linux default (unpinned) | Linux default, one CPU | PCT, timer steps | PCT, instruction steps |
|---|---|---|---|---|
| ~1 ns | 0.0% (0/300) | 0.0% (0/300) | 0.0% (0/300) | 0.0% (0/300) |
| 100 ns | 8.3% (25/300) | 0.3% (1/300) | 4.0% (12/300) | 35.3% (106/300) |
| 300 ns | 28.3% (85/300) | 0.0% (0/300) | 6.3% (19/300) | 48.7% (146/300) |
| 1 µs | 93.7% (281/300) | 0.3% (1/300) | 16.0% (48/300) | 57.0% (171/300) |
| 3 µs | 100.0% (300/300) | 1.0% (3/300) | 25.7% (77/300) | 52.3% (157/300) |
| 10 µs | 99.7% (299/300) | 3.3% (10/300) | 45.7% (137/300) | 60.7% (182/300) |
| 30 µs | 99.7% (299/300) | 33.3% (100/300) | 63.0% (189/300) | 66.7% (200/300) |
| 100 µs | 100.0% (300/300) | 100.0% (300/300) | 70.0% (210/300) | 46.7% (140/300) |

Redo of the rows invalidated by the NDEBUG oracle bug (500 runs each):
lost_update and toctou are 0% at depth 1/2/3 with timer steps and 0% with
instruction steps. Default scheduler over 2000 runs: lost_update 0.05%,
toctou 0.10% (baseline-v2.json). Crash path with RLIMIT_CORE=1:
500 order_violation runs in 0.8 s (was 25.5 s), same 48.4% rate.
