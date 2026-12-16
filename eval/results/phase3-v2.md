# task=phase3 date=2026-12-16T16:34:03+05:30 kernel=7.0.0-34-generic user=kavya-singla

Second run: after the strict-priority and 2+-live-threads fixes; before core-dump
handling and thread-creation steps (3 order_violation "hangs" were slow apport core dumps).

| experiment | runs | crash | hang | fail % | first fail | k | steps/run | timer | create | starved | secs |
|---|---|---|---|---|---|---|---|---|---|---|---|
| single lost_update d=3 | 1 | 0 | 0 | 0.0% | - | 32 | 28.0 | 7.0 | - | 0 | 0.0 |
| 500x lost_update d=1 | 500 | 0 | 0 | 0.0% | - | - | 23.1 | 6.4 | - | 0 | 1.8 |
| 500x lost_update d=2 | 500 | 0 | 0 | 0.0% | - | 28 | 23.8 | 6.8 | - | 0 | 1.8 |
| 500x lost_update d=3 | 500 | 0 | 0 | 0.0% | - | 30 | 24.4 | 6.9 | - | 0 | 1.8 |
| 500x toctou d=1 | 500 | 0 | 0 | 0.0% | - | - | 23.2 | 6.5 | - | 0 | 1.8 |
| 500x toctou d=2 | 500 | 0 | 0 | 0.0% | - | 31 | 23.8 | 6.7 | - | 0 | 1.8 |
| 500x toctou d=3 | 500 | 0 | 0 | 0.0% | - | 31 | 24.3 | 6.9 | - | 0 | 1.8 |
| 500x order_violation d=1 | 500 | 242 | 0 | 48.4% | 2 | - | 21.0 | 14.9 | - | 0 | 25.7 |
| 500x order_violation d=2 | 500 | 229 | 3 | 46.4% | 4 | 26 | 21.8 | 15.6 | - | 0 | 27.3 |
| 500x order_violation d=3 | 500 | 214 | 0 | 42.8% | 4 | 26 | 18.5 | 12.1 | - | 0 | 20.3 |
| 500x double_free d=1 | 500 | 0 | 0 | 0.0% | - | - | 25.4 | 4.6 | - | 0 | 0.9 |
| 500x double_free d=2 | 500 | 0 | 0 | 0.0% | - | 31 | 29.7 | 8.2 | - | 0 | 1.7 |
| 500x double_free d=3 | 500 | 0 | 0 | 0.0% | - | 36 | 30.8 | 8.7 | - | 0 | 1.8 |
| 200x abba_deadlock d=1 | 200 | 0 | 0 | 0.0% | - | - | 22.5 | 6.2 | - | 0 | 0.7 |
| 200x abba_deadlock d=2 | 200 | 0 | 0 | 0.0% | - | 30 | 23.3 | 6.5 | - | 0 | 0.7 |
| 200x abba_deadlock d=3 | 200 | 0 | 0 | 0.0% | - | 29 | 24.0 | 6.8 | - | 0 | 0.7 |
| 200x lost_wakeup d=1 | 200 | 0 | 0 | 0.0% | - | - | 30.9 | 8.3 | - | 0 | 0.7 |
| 200x lost_wakeup d=2 | 200 | 0 | 0 | 0.0% | - | 37 | 31.0 | 8.4 | - | 0 | 0.7 |
| 200x lost_wakeup d=3 | 200 | 0 | 0 | 0.0% | - | 36 | 31.4 | 8.7 | - | 0 | 0.7 |
| 200x spin_wait d=3 | 200 | 0 | 0 | 0.0% | - | 1549 | 586.4 | 566.4 | - | 33 | 3.2 |
| 100x contended_mutex d=3 | 100 | 0 | 0 | 0.0% | - | 316 | 313.8 | 57.0 | - | 0 | 2.5 |
