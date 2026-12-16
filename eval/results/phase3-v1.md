# Phase 3, first run (before fixes), 2026-12-16, seed 1, timer 20us

Known problems in this version: steps counted during single-thread startup;
slice expiry handed the CPU to lower-priority threads. See commit message.

| program | depth | runs | crash | hang | fail % | k | steps/run |
|---|---|---|---|---|---|---|---|
| lost_update | 1 | 500 | 0 | 0 | 0.0% | - | 149.2 |
| lost_update | 2 | 500 | 0 | 0 | 0.0% | 173 | 149.4 |
| lost_update | 3 | 500 | 0 | 0 | 0.0% | 172 | 150.0 |
| toctou | 1 | 500 | 0 | 0 | 0.0% | - | 149.8 |
| toctou | 2 | 500 | 0 | 0 | 0.0% | 173 | 149.0 |
| toctou | 3 | 500 | 0 | 0 | 0.0% | 171 | 148.9 |
| order_violation | 1 | 500 | 242 | 0 | 48.4% | - | 118.8 |
| order_violation | 2 | 500 | 351 | 0 | 70.2% | 138 | 121.5 |
| order_violation | 3 | 500 | 442 | 0 | 88.4% | 132 | 125.9 |
| double_free | 1 | 500 | 0 | 0 | 0.0% | - | 114.4 |
| double_free | 2 | 500 | 0 | 0 | 0.0% | 136 | 149.4 |
| double_free | 3 | 500 | 0 | 0 | 0.0% | 181 | 154.9 |
| abba_deadlock | 1 | 200 | 0 | 0 | 0.0% | - | 149.5 |
| abba_deadlock | 2 | 200 | 0 | 0 | 0.0% | 186 | 148.8 |
| abba_deadlock | 3 | 200 | 0 | 0 | 0.0% | 178 | 148.5 |
| lost_wakeup | 1 | 200 | 0 | 0 | 0.0% | - | 153.6 |
| lost_wakeup | 2 | 200 | 0 | 0 | 0.0% | 184 | 153.8 |
| lost_wakeup | 3 | 200 | 0 | 0 | 0.0% | 179 | 153.9 |
| spin_wait | 3 | 200 | 0 | 0 | 0.0% | 408 | 367.6 |
| contended_mutex | 3 | 100 | 0 | 0 | 0.0% | 459 | 434.6 |

Default scheduler baseline (eval/results/baseline.json): 0-0.1% over 2000 runs.
