## Bug-finding rate per run (fails / runs)

Bold = found at least once. Hang = still running after 1 s (native, rr: 5 s) or every thread blocked 50 ms in a futex (pctsched).

### Hard bugs (Linux default finds them in < 50% of runs)

| program | default | stress | rr-chaos | fifo | pct-d1 | pct-d2 | pct-d3 | pct-2cpu |
|---|---|---|---|---|---|---|---|---|
| account_bad | 0% | **0.1%** | 0% | 0% | 0% | **0.8%** | **0.4%** | 0% |
| bluetooth_driver_bad | 0% | 0% | 0% | 0% | 0% | 0% | 0% | 0% |
| carter01_bad | **0.1%** | **2.4%** | 0% | 0% | 0% | 0% | 0% | **0.3%** |
| circular_buffer_bad | **0.2%** | **7.8%** | 0% | 0% | 0% | 0% | 0% | **0.6%** |
| deadlock01_bad | 0% | **1.8%** | 0% | 0% | 0% | 0% | 0% | **0.1%** |
| queue_bad | **0.1%** | **11%** | 0% | 0% | 0% | 0% | 0% | **0.3%** |
| reorder_10_bad | 0% | 0% | 0% | 0% | 0% | 0% | 0% | 0% |
| reorder_20_bad | 0% | 0% | 0% | 0% | 0% | 0% | 0% | 0% |
| reorder_3_bad | 0% | **0.05%** | 0% | 0% | 0% | 0% | 0% | 0% |
| reorder_4_bad | 0% | 0% | 0% | 0% | 0% | 0% | 0% | 0% |
| reorder_5_bad | 0% | **0.05%** | 0% | 0% | 0% | 0% | 0% | 0% |
| stack_bad | **0.4%** | **11%** | 0% | 0% | 0% | **0.2%** | 0% | **0.3%** |
| token_ring_bad | 0% | **0.2%** | **0.7%** | 0% | 0% | **10%** | **4.3%** | 0% |
| twostage_100_bad | 0% | 0% | 0% | 0% | 0% | 0% | 0% | 0% |
| twostage_bad | **0.05%** | 0% | 0% | 0% | 0% | 0% | 0% | 0% |
| wronglock_3_bad | 0% | **0.05%** | 0% | 0% | 0% | 0% | 0% | **0.1%** |
| wronglock_bad | 0% | 0% | 0% | 0% | 0% | 0% | 0% | 0% |
| lost_update | 0% | **5.1%** | 0% | 0% | 0% | 0% | 0% | **0.8%** |
| toctou | **0.05%** | **5.5%** | 0% | 0% | 0% | 0% | 0% | **0.4%** |
| abba_deadlock | 0% | **2.0%** | 0% | 0% | 0% | 0% | 0% | **0.1%** |
| lost_wakeup | **0.1%** | **3.5%** | **0.3%** | 0% | 0% | 0% | 0% | **0.1%** |
| order_violation | 0% | **0.3%** | **32%** | 0% | **48%** | **39%** | **41%** | **0.2%** |
| double_free | 0% | **0.05%** | 0% | 0% | 0% | 0% | 0% | 0% |
| **bugs found** | **7/23** | **16/23** | **3/23** | **0/23** | **1/23** | **4/23** | **3/23** | **11/23** |

### Easy bugs (Linux default finds them in ≥ 50% of runs)

| program | default | stress | rr-chaos | fifo | pct-d1 | pct-d2 | pct-d3 | pct-2cpu |
|---|---|---|---|---|---|---|---|---|
| arithmetic_prog_bad | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| din_phil2_sat | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| din_phil3_sat | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| din_phil4_sat | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| din_phil5_sat | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| din_phil6_sat | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| din_phil7_sat | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| fsbench_bad | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| lazy01_bad | **99%** | **38%** | **50%** | **100%** | **48%** | **58%** | **59%** | **92%** |
| phase01_bad | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| sync01_bad | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| sync02_bad | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** | **100%** |
| **bugs found** | **12/12** | **12/12** | **12/12** | **12/12** | **12/12** | **12/12** | **12/12** | **12/12** |

## Runs and time to first bug (hard bugs)

Median runs-to-first-bug from the gaps between consecutive failures (bootstrap 95% CI when there are ≥ 5 failures); per-run rate with a Wilson 95% CI; expected time to the first bug = seconds per run ÷ rate. ∞ = never found.

| program | tool | runs | fails | rate (95% CI) | median runs to bug (95% CI) | per run | expected time to bug |
|---|---|---|---|---|---|---|---|
| account_bad | stress | 2000 | 2 | 0.10% (0.03–0.36) | 526 | 8.3 ms | 8.3 s |
| account_bad | pct-d2 | 1000 | 8 | 0.80% (0.41–1.57) | 111.5 (107–142) | 4.1 ms | 515.1 ms |
| account_bad | pct-d3 | 1000 | 4 | 0.40% (0.16–1.02) | 249 | 1.9 ms | 465.5 ms |
| carter01_bad | default | 2000 | 2 | 0.10% (0.03–0.36) | 292.5 | 4.5 ms | 4.5 s |
| carter01_bad | stress | 904 | 22 | 2.43% (1.61–3.66) | 27.5 (21–43) | 33.3 ms | 1.4 s |
| carter01_bad | pct-2cpu | 1000 | 3 | 0.30% (0.10–0.88) | 253 | 4.6 ms | 1.5 s |
| circular_buffer_bad | default | 2000 | 4 | 0.20% (0.08–0.51) | 263.5 | 3.4 ms | 1.7 s |
| circular_buffer_bad | stress | 2000 | 155 | 7.75% (6.66–9.00) | 8 (6–11) | 8.8 ms | 114.1 ms |
| circular_buffer_bad | pct-2cpu | 1000 | 6 | 0.60% (0.28–1.30) | 98 (33–266) | 4.2 ms | 696.0 ms |
| deadlock01_bad | stress | 1133 | 20 | 1.77% (1.15–2.71) | 28.5 (12–55.5) | 26.4 ms | 1.5 s |
| deadlock01_bad | pct-2cpu | 1000 | 1 | 0.10% (0.02–0.56) | 210 | 4.3 ms | 4.3 s |
| queue_bad | default | 2000 | 2 | 0.10% (0.03–0.36) | 946.5 | 3.5 ms | 3.5 s |
| queue_bad | stress | 2000 | 211 | 10.55% (9.28–11.97) | 7 (6–8) | 9.2 ms | 86.7 ms |
| queue_bad | pct-2cpu | 1000 | 3 | 0.30% (0.10–0.88) | 279 | 4.2 ms | 1.4 s |
| reorder_3_bad | stress | 2000 | 1 | 0.05% (0.01–0.28) | 118 | 9.1 ms | 18.1 s |
| reorder_5_bad | stress | 2000 | 1 | 0.05% (0.01–0.28) | 1002 | 9.3 ms | 18.6 s |
| stack_bad | default | 2000 | 7 | 0.35% (0.17–0.72) | 110 (49–259) | 3.4 ms | 981.5 ms |
| stack_bad | stress | 2000 | 229 | 11.45% (10.13–12.92) | 7 (6–8) | 9.2 ms | 80.5 ms |
| stack_bad | pct-d2 | 1000 | 2 | 0.20% (0.05–0.73) | 450.5 | 4.0 ms | 2.0 s |
| stack_bad | pct-2cpu | 1000 | 3 | 0.30% (0.10–0.88) | 139 | 4.1 ms | 1.4 s |
| token_ring_bad | stress | 2000 | 4 | 0.20% (0.08–0.51) | 369.5 | 8.1 ms | 4.0 s |
| token_ring_bad | rr-chaos | 300 | 2 | 0.67% (0.18–2.40) | 116 | 83.2 ms | 12.5 s |
| token_ring_bad | pct-d2 | 1000 | 102 | 10.20% (8.47–12.23) | 8 (6–8.5) | 4.4 ms | 42.7 ms |
| token_ring_bad | pct-d3 | 1000 | 43 | 4.30% (3.21–5.74) | 18 (11–26) | 4.5 ms | 104.0 ms |
| twostage_bad | default | 2000 | 1 | 0.05% (0.01–0.28) | 1757 | 3.4 ms | 6.9 s |
| wronglock_3_bad | stress | 2000 | 1 | 0.05% (0.01–0.28) | 1235 | 9.2 ms | 18.5 s |
| wronglock_3_bad | pct-2cpu | 1000 | 1 | 0.10% (0.02–0.56) | 775 | 4.4 ms | 4.4 s |
| lost_update | stress | 2000 | 101 | 5.05% (4.17–6.10) | 15 (9–17) | 8.9 ms | 176.0 ms |
| lost_update | pct-2cpu | 1000 | 8 | 0.80% (0.41–1.57) | 86.5 (22–162) | 4.1 ms | 511.4 ms |
| toctou | default | 2000 | 1 | 0.05% (0.01–0.28) | 1237 | 3.4 ms | 6.8 s |
| toctou | stress | 2000 | 110 | 5.50% (4.58–6.59) | 14 (10.5–17.5) | 8.9 ms | 162.7 ms |
| toctou | pct-2cpu | 1000 | 4 | 0.40% (0.16–1.02) | 124.5 | 4.1 ms | 1.0 s |
| abba_deadlock | stress | 1065 | 21 | 1.97% (1.29–3.00) | 33 (18–58) | 28.7 ms | 1.5 s |
| abba_deadlock | pct-2cpu | 1000 | 1 | 0.10% (0.02–0.56) | 798 | 4.2 ms | 4.2 s |
| lost_wakeup | default | 2000 | 3 | 0.15% (0.05–0.44) | 137 | 5.0 ms | 3.3 s |
| lost_wakeup | stress | 685 | 24 | 3.50% (2.37–5.16) | 18.5 (11–32) | 44.3 ms | 1.3 s |
| lost_wakeup | rr-chaos | 300 | 1 | 0.33% (0.06–1.86) | 159 | 84.8 ms | 25.4 s |
| lost_wakeup | pct-2cpu | 1000 | 1 | 0.10% (0.02–0.56) | 194 | 4.2 ms | 4.2 s |
| order_violation | stress | 2000 | 6 | 0.30% (0.14–0.65) | 281 (164.5–504.5) | 8.9 ms | 3.0 s |
| order_violation | rr-chaos | 300 | 96 | 32.00% (26.98–37.48) | 2 (2–3) | 79.5 ms | 248.3 ms |
| order_violation | pct-d1 | 1000 | 479 | 47.90% (44.82–51.00) | 2 (2–2) | 4.0 ms | 8.4 ms |
| order_violation | pct-d2 | 1000 | 389 | 38.90% (35.93–41.96) | 2 (2–2) | 1.8 ms | 4.5 ms |
| order_violation | pct-d3 | 1000 | 413 | 41.30% (38.29–44.38) | 2 (2–2) | 4.2 ms | 10.1 ms |
| order_violation | pct-2cpu | 1000 | 2 | 0.20% (0.05–0.73) | 197.5 | 4.0 ms | 2.0 s |
| double_free | stress | 2000 | 1 | 0.05% (0.01–0.28) | 1697 | 9.2 ms | 18.4 s |

## Depth sweep (pctsched, 1 CPU)

| depth | hard bugs found | mean rate on hard bugs | easy bugs found |
|---|---|---|---|
| 0 (FIFO) | 0/23 | 0.0% | 12/12 |
| 1 | 1/23 | 2.1% | 12/12 |
| 2 | 4/23 | 2.2% | 12/12 |
| 3 | 3/23 | 2.0% | 12/12 |

## Reproduction (pctsched d=3): rerun a seed 10 times

| program | failing seeds: same failure | failing seeds: other failure | failing seeds: passed | passing seeds: passed again |
|---|---|---|---|---|
| account_bad | 60% (6/10) | 0% | 40% | 100% (100/100) |
| arithmetic_prog_bad | 100% (100/100) | 0% | 0% | – (every run failed) |
| din_phil2_sat | 100% (100/100) | 0% | 0% | – (every run failed) |
| din_phil3_sat | 100% (100/100) | 0% | 0% | – (every run failed) |
| din_phil4_sat | 100% (100/100) | 0% | 0% | – (every run failed) |
| din_phil5_sat | 100% (100/100) | 0% | 0% | – (every run failed) |
| din_phil6_sat | 100% (100/100) | 0% | 0% | – (every run failed) |
| din_phil7_sat | 100% (100/100) | 0% | 0% | – (every run failed) |
| fsbench_bad | 100% (100/100) | 0% | 0% | – (every run failed) |
| lazy01_bad | 93% (93/100) | 0% | 7% | 90% (90/100) |
| order_violation | 97% (97/100) | 0% | 3% | 99% (99/100) |
| phase01_bad | 100% (100/100) | 0% | 0% | – (every run failed) |
| sync01_bad | 100% (100/100) | 0% | 0% | – (every run failed) |
| sync02_bad | 100% (100/100) | 0% | 0% | – (every run failed) |
| token_ring_bad | 82% (82/100) | 0% | 18% | 94% (94/100) |

## Bug-free programs: false positives and per-run cost

Any failure here is a false alarm (or a bug in the 'ok' program). Cost = mean wall time of one run; the last row is the geometric mean slowdown against the Linux default.

| program | default | stress | rr-chaos | fifo | pct-d1 | pct-d2 | pct-d3 | pct-2cpu |
|---|---|---|---|---|---|---|---|---|
| account_ok | 3.3 ms | 7.6 ms | 79.5 ms | 4.0 ms | 4.1 ms | 4.2 ms | 1.9 ms | 4.2 ms |
| arithmetic_prog_ok | 3.5 ms | 13.0 ms | 91.0 ms | 4.0 ms | 4.3 ms | 4.4 ms | 1.9 ms | 4.3 ms |
| circular_buffer_ok | 3.4 ms | 8.8 ms | 82.9 ms | 3.9 ms | 4.0 ms | 4.2 ms | 1.8 ms | 4.1 ms |
| din_phil2_unsat | 3.6 ms | 8.8 ms | 87.0 ms | 3.9 ms | 4.0 ms | 4.1 ms | 1.8 ms | 4.1 ms |
| din_phil3_unsat | 3.5 ms | 9.1 ms | 107.0 ms | 4.0 ms | 4.3 ms | 4.2 ms | 1.9 ms | 4.2 ms |
| din_phil4_unsat | 3.6 ms | 9.4 ms | 90.0 ms | 4.0 ms | 4.4 ms | 4.3 ms | 2.0 ms | 4.4 ms |
| din_phil5_unsat | 3.7 ms | 9.3 ms | 91.3 ms | 4.1 ms | 4.5 ms | 4.5 ms | 2.0 ms | 4.5 ms |
| din_phil6_unsat | 3.8 ms | 9.4 ms | 95.1 ms | 4.2 ms | 4.6 ms | 4.6 ms | 2.1 ms | 4.6 ms |
| din_phil7_unsat | 3.8 ms | 9.7 ms | 108.6 ms | 4.5 ms | 4.9 ms | 4.8 ms | 2.1 ms | 4.7 ms |
| fanger01_ok | 3.7 ms | 15.6 ms | 104.2 ms | 4.2 ms | 4.7 ms | 4.7 ms | 2.1 ms | 4.8 ms |
| fsbench_ok | 5.2 ms | 18.3 ms | 196.3 ms | 6.4 ms | 4.6 ms | 7.4 ms | 3.7 ms | 6.8 ms |
| indexer_ok | 4.5 ms | 14.6 ms | 147.3 ms | 5.3 ms | 3.2 ms | 5.9 ms | 2.9 ms | 5.6 ms |
| lazy01_ok | 3.6 ms | 9.2 ms | 86.0 ms | 4.0 ms | 4.1 ms | 4.2 ms | 1.9 ms | 4.2 ms |
| micro_10_ok | 3.8 ms | 8.8 ms | 90.4 ms | 4.5 ms | 4.8 ms | 4.9 ms | 2.3 ms | 4.8 ms |
| micro_2_ok | 3.4 ms | 8.1 ms | 76.2 ms | 3.9 ms | 4.0 ms | 4.0 ms | 1.8 ms | 4.0 ms |
| micro_3_ok | 3.4 ms | 8.1 ms | 79.7 ms | 3.9 ms | 4.1 ms | 4.1 ms | 1.9 ms | 4.2 ms |
| phase01_ok | 3.6 ms | 9.1 ms | 85.8 ms | 4.0 ms | 3.9 ms | 7.0 ms | 1.8 ms | 4.1 ms |
| queue_ok | 3.5 ms | 8.9 ms | 88.4 ms | 4.0 ms | 3.9 ms | 4.1 ms | 1.9 ms | 4.2 ms |
| stack_ok | 3.4 ms | 9.0 ms | 83.6 ms | 3.7 ms | 4.0 ms | 4.1 ms | 4.2 ms | 4.0 ms |
| stateful01_ok | 3.4 ms | 9.0 ms | 81.7 ms | 4.0 ms | 4.0 ms | 4.0 ms | 4.3 ms | 4.1 ms |
| stateful06_ok | 3.4 ms | 9.0 ms | 83.5 ms | 3.9 ms | 4.1 ms | 4.1 ms | 4.3 ms | 4.1 ms |
| stateful20_ok | 3.5 ms | 9.1 ms | 85.5 ms | 4.0 ms | 4.0 ms | 4.1 ms | 4.5 ms | 4.2 ms |
| sync01_ok | 3.6 ms | 10.2 ms | 85.6 ms | 4.0 ms | 4.1 ms | 4.3 ms | 4.5 ms | 4.3 ms |
| sync02_ok | 4.0 ms | 43.9 ms | 104.9 ms ⚠ 1/50 failed | 4.6 ms | 4.7 ms | 4.9 ms | 4.7 ms | 4.8 ms |
| spin_wait | 3.4 ms | 9.4 ms | 101.3 ms | 9.3 ms | 25.0 ms | 13.6 ms | 25.1 ms | 4.1 ms |
| contended_mutex | 27.3 ms | 31.9 ms | 145.2 ms | 27.8 ms | 24.4 ms | 24.5 ms | 28.6 ms | 26.9 ms |
| **slowdown (geomean)** | 1.0× | 2.8× | 24.3× | 1.2× | 1.2× | 1.3× | 0.8× | 1.2× |

