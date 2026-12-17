## Per-run cost, tools interleaved (median over rounds, ms per run, setup included)

| program | default | stress | rr-chaos | fifo | pct-d3 | pct-2cpu |
|---|---|---|---|---|---|---|
| account_ok | 1.80 | 7.91 | 41.67 | 3.14 | 3.65 | 3.65 |
| din_phil7_unsat | 1.91 | 9.59 | 52.43 | 3.64 | 3.65 | 3.65 |
| fsbench_ok | 2.52 | 14.37 | 102.79 | 4.65 | 5.15 | 5.15 |
| indexer_ok | 2.17 | 11.73 | 80.83 | 4.15 | 4.65 | 4.15 |
| micro_10_ok | 1.96 | 8.44 | 50.43 | 3.65 | 3.65 | 3.65 |
| stateful20_ok | 1.79 | 8.68 | 47.12 | 3.14 | 3.65 | 3.65 |
| spin_wait | 1.81 | 9.02 | 44.07 | 9.16 | 12.66 | 3.65 |
| contended_mutex | 23.39 | 31.22 | 82.59 | 25.70 | 27.20 | 27.20 |

## Slowdown vs Linux default (same round; median, range over rounds)

| program | default | stress | rr-chaos | fifo | pct-d3 | pct-2cpu |
|---|---|---|---|---|---|---|
| account_ok | 1.00× (1.00–1.00) | 4.34× (4.16–4.55) | 23.14× (22.79–24.06) | 1.75× (1.71–1.85) | 1.98× (1.72–2.07) | 2.00× (1.75–2.14) |
| din_phil7_unsat | 1.00× (1.00–1.00) | 4.96× (4.87–5.08) | 27.49× (26.20–40.97) | 1.88× (1.71–1.91) | 1.91× (1.71–2.00) | 1.91× (1.89–2.00) |
| fsbench_ok | 1.00× (1.00–1.00) | 5.69× (5.48–5.82) | 41.11× (39.71–50.70) | 1.84× (1.82–1.87) | 2.04× (2.01–2.07) | 2.04× (2.01–2.07) |
| indexer_ok | 1.00× (1.00–1.00) | 5.35× (5.02–5.42) | 36.97× (33.28–40.85) | 1.88× (1.69–1.92) | 2.12× (1.92–2.18) | 1.92× (1.88–2.15) |
| micro_10_ok | 1.00× (1.00–1.00) | 4.35× (3.75–4.65) | 25.40× (22.99–26.12) | 1.83× (1.56–1.88) | 1.88× (1.83–2.14) | 1.86× (1.81–1.90) |
| stateful20_ok | 1.00× (1.00–1.00) | 4.88× (4.76–5.00) | 26.25× (25.15–32.82) | 1.75× (1.71–1.77) | 2.03× (1.99–2.06) | 2.03× (1.75–2.06) |
| spin_wait | 1.00× (1.00–1.00) | 4.86× (4.70–5.08) | 24.36× (23.68–26.91) | 4.95× (4.80–5.06) | 6.85× (6.72–7.27) | 2.01× (1.69–2.24) |
| contended_mutex | 1.00× (1.00–1.00) | 1.34× (1.31–1.36) | 3.53× (3.47–4.25) | 1.10× (1.10–1.10) | 1.16× (1.14–1.16) | 1.16× (1.16–1.16) |
| **geomean** | **1.00×** | **4.16×** | **22.03×** | **1.94×** | **2.17×** | **1.84×** |

## pctsched: time inside runs vs setup (median ms per run)

| program | tool | in runs | whole batch | setup share |
|---|---|---|---|---|
| account_ok | fifo | 1.80 | 3.14 | 43% |
| account_ok | pct-d3 | 1.98 | 3.65 | 46% |
| account_ok | pct-2cpu | 1.91 | 3.65 | 48% |
| din_phil7_unsat | fifo | 2.06 | 3.64 | 43% |
| din_phil7_unsat | pct-d3 | 2.19 | 3.65 | 40% |
| din_phil7_unsat | pct-2cpu | 2.12 | 3.65 | 42% |
| fsbench_ok | fifo | 3.33 | 4.65 | 28% |
| fsbench_ok | pct-d3 | 3.72 | 5.15 | 28% |
| fsbench_ok | pct-2cpu | 3.41 | 5.15 | 34% |
| indexer_ok | fifo | 2.61 | 4.15 | 37% |
| indexer_ok | pct-d3 | 2.85 | 4.65 | 39% |
| indexer_ok | pct-2cpu | 2.71 | 4.15 | 35% |
| micro_10_ok | fifo | 2.15 | 3.65 | 41% |
| micro_10_ok | pct-d3 | 2.36 | 3.65 | 35% |
| micro_10_ok | pct-2cpu | 2.24 | 3.65 | 39% |
| stateful20_ok | fifo | 1.90 | 3.14 | 40% |
| stateful20_ok | pct-d3 | 1.98 | 3.65 | 46% |
| stateful20_ok | pct-2cpu | 1.95 | 3.65 | 47% |
| spin_wait | fifo | 7.94 | 9.16 | 13% |
| spin_wait | pct-d3 | 10.15 | 12.66 | 20% |
| spin_wait | pct-2cpu | 1.91 | 3.65 | 48% |
| contended_mutex | fifo | 24.29 | 25.70 | 5% |
| contended_mutex | pct-d3 | 24.61 | 27.20 | 10% |
| contended_mutex | pct-2cpu | 24.69 | 27.20 | 9% |

Power state during the run: [('1', 'powersave', 'balance_performance')]; mean CPU clock 1583–4020 MHz (sampled before each program's batch).
Failures in bug-free programs: 0 batches 
