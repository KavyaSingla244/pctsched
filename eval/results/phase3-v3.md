# task=phase3 date=2026-12-16T16:40:13+05:30 kernel=7.0.0-34-generic user=kavya-singla

Third run: all Phase 3 fixes (strict priority, 2+-live steps, thread-creation steps,
core-dump grace). Timer-density rows test whether more frequent time-based steps help
sub-microsecond windows: they do not (0/1000 at 5us and 2us).

| experiment | runs | crash | hang | fail % | first fail | k | steps/run | timer | create | starved | secs |
|---|---|---|---|---|---|---|---|---|---|---|---|
| single lost_update d=3 | 1 | 0 | 0 | 0.0% | - | 34 | 31.0 | 8.0 | 2.0 | 0 | 0.0 |
| 500x lost_update d=1 | 500 | 0 | 0 | 0.0% | - | - | 25.2 | 6.4 | 2.0 | 0 | 1.8 |
| 500x lost_update d=2 | 500 | 0 | 0 | 0.0% | - | 34 | 25.6 | 6.6 | 2.0 | 0 | 1.8 |
| 500x lost_update d=3 | 500 | 0 | 0 | 0.0% | - | 33 | 26.1 | 6.9 | 2.0 | 0 | 1.8 |
| 500x toctou d=1 | 500 | 0 | 0 | 0.0% | - | - | 25.1 | 6.4 | 2.0 | 0 | 1.7 |
| 500x toctou d=2 | 500 | 0 | 0 | 0.0% | - | 32 | 25.5 | 6.6 | 2.0 | 0 | 1.8 |
| 500x toctou d=3 | 500 | 0 | 0 | 0.0% | - | 32 | 25.9 | 6.7 | 2.0 | 0 | 1.8 |
| 500x order_violation d=1 | 500 | 242 | 0 | 48.4% | 2 | - | 22.2 | 15.1 | 1.0 | 0 | 25.5 |
| 500x order_violation d=2 | 500 | 233 | 0 | 46.6% | 4 | 27 | 20.8 | 13.6 | 1.0 | 0 | 21.8 |
| 500x order_violation d=3 | 500 | 217 | 0 | 43.4% | 4 | 26 | 19.7 | 12.3 | 1.0 | 0 | 20.3 |
| 500x double_free d=1 | 500 | 0 | 0 | 0.0% | - | - | 27.4 | 4.7 | 2.0 | 0 | 0.9 |
| 500x double_free d=2 | 500 | 0 | 0 | 0.0% | - | 33 | 31.4 | 8.1 | 2.0 | 0 | 1.7 |
| 500x double_free d=3 | 500 | 0 | 0 | 0.0% | - | 36 | 32.6 | 9.0 | 2.0 | 0 | 1.8 |
| 200x abba_deadlock d=1 | 200 | 0 | 0 | 0.0% | - | - | 24.9 | 6.6 | 2.0 | 0 | 0.7 |
| 200x abba_deadlock d=2 | 200 | 0 | 0 | 0.0% | - | 32 | 25.2 | 6.5 | 2.0 | 0 | 0.7 |
| 200x abba_deadlock d=3 | 200 | 0 | 0 | 0.0% | - | 33 | 25.9 | 6.9 | 2.0 | 0 | 0.7 |
| 200x lost_wakeup d=1 | 200 | 0 | 0 | 0.0% | - | - | 32.9 | 8.3 | 2.0 | 0 | 0.7 |
| 200x lost_wakeup d=2 | 200 | 0 | 0 | 0.0% | - | 38 | 32.8 | 8.4 | 2.0 | 0 | 0.7 |
| 200x lost_wakeup d=3 | 200 | 0 | 0 | 0.0% | - | 38 | 33.2 | 8.4 | 2.0 | 0 | 0.7 |
| 1000x lost_update d=3 timer=5us | 1000 | 0 | 0 | 0.0% | - | 58 | 42.2 | 23.2 | 2.0 | 0 | 3.8 |
| 1000x lost_update d=3 timer=2us | 1000 | 0 | 0 | 0.0% | - | 63 | 52.0 | 33.0 | 2.0 | 0 | 3.8 |
| 200x spin_wait d=3 | 200 | 0 | 0 | 0.0% | - | 1591 | 459.9 | 437.9 | 2.0 | 9 | 2.3 |
| 100x contended_mutex d=3 | 100 | 0 | 0 | 0.0% | - | 283 | 312.9 | 54.0 | 4.0 | 0 | 2.4 |
