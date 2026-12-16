# task=spike2 date=2026-12-16T16:53:37+05:30 kernel=7.0.0-34-generic user=kavya-singla

Spike stage 2: PCT steps from a user-instruction counter (timer off). Counter
steps work and the count probe confirms overflows land in user code, but no
tiny-window bug is found: the lost_update loop is ~400 user instructions
(~0.1 us) per thread, and a kick from the overflow NMI takes ~3 us to preempt.

| experiment | runs | crash | hang | fail % | first fail | k | steps/run | timer | create | instr | starved | secs |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| pmu probes (count re-check) | (no result) |||||||||||
| single lost_update d=3 instr=1000 | 1 | 0 | 0 | 0.0% | - | 29 | 29.0 | 0.0 | 2.0 | 6.0 | 0 | 0.0 |
| 500x lost_update d=3 instr=5000 | 500 | 0 | 0 | 0.0% | - | 24 | 20.3 | 0.0 | 2.0 | 0.9 | 0 | 2.0 |
| 500x toctou d=3 instr=5000 | 500 | 0 | 0 | 0.0% | - | 25 | 20.2 | 0.0 | 2.0 | 0.9 | 0 | 2.0 |
| 500x order_violation d=3 instr=5000 | 500 | 208 | 0 | 41.6% | 2 | 11 | 7.9 | 0.0 | 1.0 | 0.4 | 0 | 22.6 |
| 500x double_free d=3 instr=5000 | 500 | 0 | 0 | 0.0% | - | 28 | 25.2 | 0.0 | 2.0 | 1.3 | 0 | 0.9 |
| 200x abba_deadlock d=3 instr=5000 | 200 | 0 | 0 | 0.0% | - | 24 | 19.8 | 0.0 | 2.0 | 0.8 | 0 | 0.7 |
| 200x lost_wakeup d=3 instr=5000 | 200 | 0 | 0 | 0.0% | - | 29 | 26.1 | 0.0 | 2.0 | 1.0 | 0 | 0.8 |
| 500x lost_update d=3 instr=1000 | 500 | 0 | 0 | 0.0% | - | 28 | 24.1 | 0.0 | 2.0 | 4.7 | 0 | 2.0 |
| 500x toctou d=3 instr=1000 | 500 | 0 | 0 | 0.0% | - | 29 | 23.8 | 0.0 | 2.0 | 4.4 | 0 | 2.0 |
| 500x order_violation d=3 instr=1000 | 500 | 194 | 0 | 38.8% | 4 | 13 | 9.6 | 0.0 | 1.0 | 2.0 | 0 | 20.8 |
| 500x double_free d=3 instr=1000 | 500 | 0 | 0 | 0.0% | - | 34 | 30.1 | 0.0 | 2.0 | 6.2 | 0 | 1.0 |
| 200x abba_deadlock d=3 instr=1000 | 200 | 0 | 0 | 0.0% | - | 29 | 23.6 | 0.0 | 2.0 | 4.5 | 0 | 0.7 |
| 200x lost_wakeup d=3 instr=1000 | 200 | 0 | 0 | 0.0% | - | 33 | 25.4 | 0.0 | 2.0 | 0.5 | 0 | 0.8 |
| 500x lost_update d=1 instr=1000 | 500 | 0 | 0 | 0.0% | - | - | 19.0 | 0.0 | 2.0 | 0.2 | 0 | 1.9 |
| 500x lost_update d=2 instr=1000 | 500 | 0 | 0 | 0.0% | - | 28 | 23.6 | 0.0 | 2.0 | 4.6 | 0 | 2.0 |
| 200x spin_wait d=3 instr=1000 | 200 | 0 | 0 | 0.0% | - | 2540 | 85.3 | 0.0 | 2.0 | 63.4 | 143 | 7.4 |
| 100x contended_mutex d=3 instr=1000 | 100 | 0 | 0 | 0.0% | - | 277 | 287.3 | 0.0 | 4.0 | 27.6 | 0 | 2.6 |
