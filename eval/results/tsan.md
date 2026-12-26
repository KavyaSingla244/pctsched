# ThreadSanitizer on the same targets

Every SCTBench program, the bug corpus and the five real-application bugs (plus
the controls) were built with `-fsanitize=thread` (`build-tsan`) and run natively
30 times each under `setarch -R`, by `eval/tsan.py`. TSan reports a data race,
lock-order inversion or use-after-free when the accesses happen in a run, even if
the bad order does not. So this table counts **relevant reports**, separately from
the program's own failure check. Raw data: `tsan-data.json`.

**Setup note.** Without `setarch -R` (ASLR off for the process), TSan aborts most runs
at start-up on this kernel ("FATAL: ThreadSanitizer: unexpected memory mapping"). With
it, no run of any of the 67 programs hit a TSan setup failure.

## The 23 hard bugs

| | hard bugs (of 23) |
|---|---|
| TSan: relevant report in at least 1 of 30 runs | **15** |
| pctsched, 1 CPU / 2 CPUs (phase7) | 3 / 11 |
| Linux + stress-ng (phase7) | 16 |
| TSan **or** pctsched (any mode) | **22** |

* **TSan reports the bug in all 30 runs** wherever it finds it at all. It needs no
  luck: the reports are data races or lock-order inversions, and the program itself
  rarely fails.
* **TSan misses 8.** Two of them, account_bad and token_ring_bad, produce only
  "thread leak" reports (`main` never joins its threads), which are unrelated to the
  bug. TSan reports nothing at all for the other six: circular_buffer, queue, stack,
  twostage, toctou and lost_wakeup. These are ordering and atomicity bugs between
  correctly synchronised accesses, or bugs on atomics. pctsched finds 7 of the 8;
  stress-ng also finds the same 7. No tool finds twostage_bad.
* **False alarms.** On the 27 bug-free programs, TSan gives a relevant report on 10.
  Six are "potential deadlock" (lock-order-inversion) reports on the dining
  philosophers `*_unsat` variants, which cannot deadlock. Four are data races in
  `indexer_ok` and `micro_{2,3,10}_ok`, whose races are real but cannot break the
  program's check. pctsched reports a failure only when the program actually
  crashes, fails its check or hangs, so it has no such category (0 false alarms in
  phase7).

## Real applications

| program | TSan relevant report (runs) | program failed under the TSan build (runs) |
|---|---|---|
| aget | 30 / 30: data races in `http_get` and `startHTTP` | 0 / 30 |
| pbzip2 | 30 / 30: heap-use-after-free and SEGV in `queueDelete`, consumer races | the crash itself, 30 / 30 |
| StringBuffer | 0 / 30 | 30 / 30: its assertion fails under TSan's timing |
| qsort_mt | 30 / 30: data race in `allocate_thread` (not confirmed to be the result-check bug) | 0 / 30 |
| SafeStack | 0 / 30 | 0 / 30 |
| bzip2smp (no bug) | 0 / 30 | 0 / 30 |

* TSan's slowdown shifts the timing enough that **pbzip2 crashes in every run**. In
  the equal-time comparison, Linux, stress-ng and rr never crashed it, and pctsched
  did 28 times in 528 runs.
* For **StringBuffer**, an atomicity violation between properly locked calls, TSan
  stays silent. But its slowdown makes the assertion fail in every run.

## The nng use-after-free (current open-source code)

| nng `pipe_test -E "pipe reject"`, TSan build | TSan warnings | test failures |
|---|---|---|
| unmodified source | **0 / 330** | 0 / 330 |
| with a 1 ms sleep widening the window | 29 / 30 heap-use-after-free | 29 / 30 |

The free and the later use are ordered by the socket's lock and the pipe's reference
count, so there is no data race for TSan to report. It reports the use-after-free
only in a run where it actually happens, and on unmodified code that never happened
in 330 runs. pctsched produced that order in 12 of 130 runs.

## Cost

TSan's run time is about **37×** the native run time: the geometric mean over the 42
programs without hangs, setup included, from this harness's per-run times. This is a
rough figure, not measured with the interleaved overhead harness. For comparison,
pctsched is 2.2× on 1 CPU and 1.8× on 2 CPUs in `overhead.md`.

## Reading

TSan and pctsched answer different questions. TSan finds **data races**, cheaply and
without luck, but reports races that cannot break the program and is blind to
ordering, atomicity and lifetime bugs between properly synchronised accesses.
pctsched finds bugs only by making them **happen**, so every report is a real failure
with a schedule to replay. Its blind spot is the opposite one: races inside a few
instructions. Run together they found 22 of the 23 hard bugs. The practical
recommendation is to run TSan in CI and pctsched against the failure modes TSan
cannot see.

## Per-program tables

### Bugs

| program | TSan warned (runs) | program failed (runs) | TSan report summaries |
|---|---|---|---|
| abba_deadlock | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/own_bugs/abba_deadlock.c:14 in t1 (30) |
| account_bad | 30/30 | 0/30 | thread leak bench/sctbench/cs/account_bad.c:45 in main (30); thread leak bench/sctbench/cs/account_bad.c:46 in main (30); thread leak bench/sctbench/cs/account_bad.c:47 in main (30) |
| arithmetic_prog_bad | 0/30 | 30/30 |  |
| bluetooth_driver_bad | 30/30 | 0/30 | data race bench/sctbench/cs/bluetooth_driver_bad.c:21 in BCSP_IoIncrement (30) |
| carter01_bad | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/carter01_bad.c:7 in t1 (30) |
| circular_buffer_bad | 0/30 | 0/30 |  |
| deadlock01_bad | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/deadlock01_bad.c:9 in thread1 (30) |
| din_phil2_sat | 30/30 | 30/30 | data race bench/sctbench/cs/din_phil2_sat.c:30 in thread1 (30); lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil2_sat.c:25 in thread1 (30) |
| din_phil3_sat | 30/30 | 30/30 | data race bench/sctbench/cs/din_phil3_sat.c:30 in thread1 (30); lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil3_sat.c:25 in thread1 (30) |
| din_phil4_sat | 30/30 | 30/30 | data race bench/sctbench/cs/din_phil4_sat.c:30 in thread1 (30); lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil4_sat.c:25 in thread1 (30) |
| din_phil5_sat | 30/30 | 30/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil5_sat.c:25 in thread1 (30) |
| din_phil6_sat | 30/30 | 30/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil6_sat.c:25 in thread1 (30) |
| din_phil7_sat | 0/30 | 30/30 |  |
| double_free | 30/30 | 0/30 | data race bench/own_bugs/double_free.c:12 in release (30) |
| fsbench_bad | 0/30 | 30/30 |  |
| lazy01_bad | 0/30 | 30/30 |  |
| lost_update | 30/30 | 0/30 | data race bench/own_bugs/lost_update.c:15 in worker (30) |
| lost_wakeup | 0/30 | 0/30 |  |
| order_violation | 2/30 | 28/30 | data race bench/own_bugs/order_violation.c:13 in worker (2) |
| phase01_bad | 0/30 | 30/30 |  |
| queue_bad | 0/30 | 0/30 |  |
| reorder_10_bad | 30/30 | 0/30 | data race build-tsan/bench/sctbench/reorder_bad.c:71 in setThread (30); data race build-tsan/bench/sctbench/reorder_bad.c:72 in setThread (30) |
| reorder_20_bad | 30/30 | 0/30 | data race build-tsan/bench/sctbench/reorder_bad.c:71 in setThread (30); data race build-tsan/bench/sctbench/reorder_bad.c:72 in setThread (30) |
| reorder_3_bad | 30/30 | 0/30 | data race build-tsan/bench/sctbench/reorder_bad.c:71 in setThread (30); data race build-tsan/bench/sctbench/reorder_bad.c:72 in setThread (28); data race build-tsan/bench/sctbench/reorder_bad.c:78 in checkThread (2) |
| reorder_4_bad | 30/30 | 0/30 | data race build-tsan/bench/sctbench/reorder_bad.c:71 in setThread (30); data race build-tsan/bench/sctbench/reorder_bad.c:72 in setThread (30) |
| reorder_5_bad | 30/30 | 0/30 | data race build-tsan/bench/sctbench/reorder_bad.c:71 in setThread (30); data race build-tsan/bench/sctbench/reorder_bad.c:72 in setThread (30) |
| stack_bad | 0/30 | 0/30 |  |
| sync01_bad | 0/30 | 30/30 |  |
| sync02_bad | 0/30 | 30/30 |  |
| toctou | 0/30 | 0/30 |  |
| token_ring_bad | 30/30 | 0/30 | thread leak bench/sctbench/cs/token_ring_bad.c:50 in main (30); thread leak bench/sctbench/cs/token_ring_bad.c:51 in main (30); thread leak bench/sctbench/cs/token_ring_bad.c:52 in main (30) |
| twostage_100_bad | 30/30 | 0/30 | data race build-tsan/bench/sctbench/twostage_bad.c:20 in funcA (30) |
| twostage_bad | 0/30 | 0/30 |  |
| wronglock_3_bad | 30/30 | 0/30 | data race build-tsan/bench/sctbench/wronglock_bad.c:32 in funcB (30) |
| wronglock_bad | 30/30 | 0/30 | data race bench/sctbench/cs/wronglock_bad.c:32 in funcB (30) |
| aget | 30/30 | 0/30 | data race bench/sctbench/real/conc-bugs/aget-bug2/aget-devel/Aget.c:182 in startHTTP (30); data race bench/sctbench/real/conc-bugs/aget-bug2/aget-devel/Aget.c:197 in startHTTP (30); data race bench/sctbench/real/conc-bugs/aget-bug2/aget-devel/Download.c:159 in http_get (30) |
| pbzip2 | 30/30 | 0/30 | SEGV nptl/pthread_mutex_unlock.c:51 in __GI___pthread_mutex_unlock_usercnt (30); data race bench/sctbench/real/conc-bugs/pbzip2-0.9.4/pbzip2-0.9.4/pbzip2.cpp:1046 in queueDelete(queue*) (30); data race bench/sctbench/real/conc-bugs/pbzip2-0.9.4/pbzip2-0.9.4/pbzip2.cpp:1048 in queueDelete(queue*) (30) |
| qsort_mt | 30/30 | 0/30 | data race bench/sctbench/real/inspect_benchmarks/qsort_mt.c:324 in allocate_thread (30) |
| safestack | 0/30 | 0/30 |  |
| stringbuffer | 0/30 | 30/30 |  |

### Bug-free programs

| program | TSan warned (runs) | program failed (runs) | TSan report summaries |
|---|---|---|---|
| account_ok | 30/30 | 0/30 | thread leak bench/sctbench/cs/account_ok.c:45 in main (30); thread leak bench/sctbench/cs/account_ok.c:46 in main (30); thread leak bench/sctbench/cs/account_ok.c:47 in main (30) |
| arithmetic_prog_ok | 0/30 | 0/30 |  |
| circular_buffer_ok | 0/30 | 0/30 |  |
| contended_mutex | 0/30 | 0/30 |  |
| din_phil2_unsat | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil2_unsat.c:24 in thread1 (30) |
| din_phil3_unsat | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil3_unsat.c:24 in thread1 (30) |
| din_phil4_unsat | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil4_unsat.c:24 in thread1 (30) |
| din_phil5_unsat | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil5_unsat.c:24 in thread1 (30) |
| din_phil6_unsat | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil6_unsat.c:24 in thread1 (30) |
| din_phil7_unsat | 30/30 | 0/30 | lock-order-inversion (potential deadlock) bench/sctbench/cs/din_phil7_unsat.c:24 in thread1 (30) |
| fanger01_ok | 0/30 | 0/30 |  |
| fsbench_ok | 0/30 | 0/30 |  |
| indexer_ok | 30/30 | 0/30 | data race bench/sctbench/cs/indexer_ok.c:65 in main (30) |
| lazy01_ok | 0/30 | 0/30 |  |
| micro_10_ok | 30/30 | 0/30 | data race bench/sctbench/cs/micro_10_ok.c:1043 in t10 (30); data race bench/sctbench/cs/micro_10_ok.c:123 in t2 (30); data race bench/sctbench/cs/micro_10_ok.c:238 in t3 (30) |
| micro_2_ok | 30/30 | 0/30 | data race bench/sctbench/cs/micro_2_ok.c:124 in t2 (30); thread leak bench/sctbench/cs/micro_2_ok.c:243 in main (30); thread leak bench/sctbench/cs/micro_2_ok.c:244 in main (30) |
| micro_3_ok | 30/30 | 0/30 | data race bench/sctbench/cs/micro_3_ok.c:123 in t2 (30); data race bench/sctbench/cs/micro_3_ok.c:238 in t3 (30); thread leak bench/sctbench/cs/micro_3_ok.c:355 in main (30) |
| phase01_ok | 0/30 | 0/30 |  |
| queue_ok | 0/30 | 0/30 |  |
| spin_wait | 0/30 | 0/30 |  |
| stack_ok | 0/30 | 0/30 |  |
| stateful01_ok | 0/30 | 0/30 |  |
| stateful06_ok | 0/30 | 0/30 |  |
| stateful20_ok | 30/30 | 0/30 | thread leak bench/sctbench/cs/stateful20_ok.c:52 in main (30) |
| sync01_ok | 0/30 | 0/30 |  |
| sync02_ok | 0/30 | 0/30 |  |
| bzip2smp | 0/30 | 0/30 |  |
