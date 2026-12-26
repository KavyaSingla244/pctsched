# Bug hunt on current open-source code

Goal: find a real, previously unknown concurrency bug in current open-source C code,
not a benchmark bug with a known answer.

* **Targets**, shallow clones of the default branch, built with ASan
  (`abort_on_error=1`):
  * C-Thread-Pool 2b56942
  * mbrossard/threadpool 9f7df71
  * pigz fe4894f
  * nng a19fd17 (2026-12-11), 25 unit-test binaries
  * libevent d7e23b6, 6 threading regression tests
* **Modes:** `pct-d2`, `pct-d3`, `pct-2cpu` (d=3 on 2 CPUs).
* **Budget:** 45–300 s per cell, about 2 h in total.
* **Harness:** `eval/wild.py`, run as root through `scripts/run_root.sh wild`.
* **Full tables:** `wild-tables.txt`.

## Result: one new heap-use-after-free in nng

`src/sp/pipe_test -E "pipe reject"` aborted with an ASan heap-use-after-free.

| mode | failures / runs |
|------|-----------------|
| pct-d2 | 5 / 65 |
| pct-d3 | 7 / 65 |
| pct-2cpu | 0 / 70 |
| native, no pctsched | 0 / 3200 |

All 12 failures share one ASan signature.

**Details withheld.** The root cause, stack traces, recorded schedule, widened-window
reproduction (30/30) and tested fix (0/30 after the fix) were reported
privately to the nng maintainers on 2026-12-26 (GitHub security advisory). They will be published here once the maintainers
have triaged the report.

## Other failures, not bugs in the targets

* **nng pair1-poly**: `pair1_poly_test.c:137`, `tx_drop` stat wait, failed 23/32
  under d2 and d3. The test closes `c1` and immediately sends to `p1`, expecting a
  drop. That holds only if the close has already reached `s1`, which nothing
  guarantees. It fails even in calibration runs with no change points, so pinning the
  test to one core alone triggers it. This is a timing assumption in the test, not a
  defect in the library.

## Not found

* **C-Thread-Pool `thpool_destroy` UAF** (found earlier by reading the code; confirmed
  with a sleep-widened copy): 0 failures in about 76,000 runs across all three modes
  and both harness shapes. The window is about two instructions (a decrement and an
  unlock, with no syscall). With 1000-instruction PMU steps, a change point lands
  inside it with probability around 10⁻³ per lifecycle, and the other thread must also
  be polling at that moment. This is the limitation already documented: switch points
  are coarser than instruction-level races.
* pigz (23,410 runs), mbrossard/threadpool, the other 23 nng binaries and all libevent
  tests: no failures.

## pctsched defects this hunt exposed

Three cells ended with 0 recorded runs because the kernel's sched_ext watchdog ejected
pctsched: "runnable task stall … failed to run for 5 s".

| target | mode | stalled thread |
|--------|------|----------------|
| tp-heavy | all modes | |
| tp-thrdtest | pct-2cpu | |
| nng-aio | pct-d3 | `nng:poll:epoll` |

The 20 ms starvation guard should make a 5 s stall impossible, so some runnable thread
escapes the guard.

**Cause.** The guard looked only at how long the *running* thread had run without a
break. When higher-priority threads take turns in short bursts, each blocking before
20 ms, no runner ever qualifies. A low-priority runnable thread then waits forever.
That fits all three targets: `tp_heavy`'s main thread polls with `usleep(10)` while
64 pools hand tasks along, and nng and `tp_thrdtest` hand work between condvar
waiters.

**Fix (bpf/pct.bpf.c).** Each queued thread records when it started waiting. On every
tick the guard walks the shared DSQ using the kernel's `bpf_iter_scx_dsq_*` kfuncs.
If any thread has waited `starve_ns`, it demotes the runner exactly as it demotes a
hog. Each thread that outranks the waiter is demoted at its next tick, so the waiter
runs within about `starve_ns` plus one tick per such thread. The run summary now
counts these demotions separately.

**Regression test.** `tests/starve_burst.c` has two threads pass a token in 20 µs
turns while a third needs 60 ms of CPU. Validation runs as root with
`scripts/run_root.sh stall-check`: the pre-fix build against the fixed build on
`starve_burst`, then the three ejected cells rerun with the hunt's seeds.

**Validation** (`stall-check.log`). The new BPF code passes the verifier.

| run | pre-fix | fixed |
|-----|---------|-------|
| `starve_burst` d3 | ejected in run 1 (stall 5.06 s) | 30/30 ok |
| `starve_burst` d2 | | 30/30 ok |
| `starve_burst` 2cpu | | 30/30 ok |
| `tp-heavy`, all 3 modes | ejected in every mode | 33 runs, 0 failures, no ejection |
| `tp-thrdtest` (pre-fix: pct-2cpu) | ejected in pct-2cpu | 1938 runs, 0 failures, no ejection |
| `nng-aio` (pre-fix: pct-d3) | ejected in pct-d3 | 39 runs, 0 failures, no ejection |

All reruns use the hunt's seeds. In the `tp-heavy` cells, all 303 demotions came from
aging and none from the old runner-time rule, so the old guard could not have
prevented these stalls. The fix closes the defect; the reruns found no new bugs.
One ejection also ends the whole cell, so a stall costs the rest of that cell's budget
as well.
