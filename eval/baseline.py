#!/usr/bin/env python3
"""Measure how often each bug program fails under the default Linux scheduler.

Every program runs N times, one at a time; each run is classified as:
  ok     exit 0
  crash  killed by a signal (SIGSEGV, SIGABRT from assert/glibc, ...)
  hang   still running after --timeout seconds (deadlock / lost wakeup)
  error  nonzero exit code

These are the "default EEVDF" baseline numbers that the PCT scheduler must
beat. Results are printed as a table and written to JSON.

  python3 eval/baseline.py --runs 2000 --out eval/results/baseline.json
"""
import argparse
import json
import os
import platform
import resource
import signal
import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_PROGRAMS = ["lost_update", "toctou", "abba_deadlock", "lost_wakeup",
                    "order_violation", "double_free", "spin_wait"]


def run_once(path: Path, timeout: float) -> str:
    # New session so a hung program and its threads can be killed as a group.
    # RLIMIT_CORE of exactly 1 byte: the kernel then skips a piped core
    # handler (apport), which otherwise costs ~1s per crash.
    p = subprocess.Popen([str(path)], stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, start_new_session=True,
                         preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (1, 1)))
    try:
        rc = p.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        p.wait()
        return "hang"
    if rc == 0:
        return "ok"
    if rc < 0:
        return "crash"
    return "error"


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", type=int, default=2000)
    ap.add_argument("--timeout", type=float, default=1.0)
    ap.add_argument("--bin-dir", type=Path, default=ROOT / "build" / "bench")
    ap.add_argument("--out", type=Path, default=ROOT / "eval" / "results" / "baseline.json")
    ap.add_argument("programs", nargs="*", default=DEFAULT_PROGRAMS)
    args = ap.parse_args()

    results = {}
    print(f"{'program':<16}{'runs':>7}{'ok':>7}{'crash':>7}{'hang':>6}{'error':>7}"
          f"{'fail %':>9}{'first fail':>12}{'secs':>7}")
    for prog in args.programs:
        path = args.bin_dir / prog
        counts = {"ok": 0, "crash": 0, "hang": 0, "error": 0}
        first_fail = None
        t0 = time.monotonic()
        for i in range(1, args.runs + 1):
            outcome = run_once(path, args.timeout)
            counts[outcome] += 1
            if outcome != "ok" and first_fail is None:
                first_fail = i
        elapsed = time.monotonic() - t0
        fails = args.runs - counts["ok"]
        rate = 100.0 * fails / args.runs
        results[prog] = {**counts, "runs": args.runs, "fail_rate": fails / args.runs,
                         "first_fail_run": first_fail, "seconds": round(elapsed, 2)}
        print(f"{prog:<16}{args.runs:>7}{counts['ok']:>7}{counts['crash']:>7}"
              f"{counts['hang']:>6}{counts['error']:>7}{rate:>8.2f}%"
              f"{str(first_fail or '-'):>12}{elapsed:>7.1f}", flush=True)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    meta = {"kernel": platform.release(), "cpus": os.cpu_count(),
            "scheduler": "default (EEVDF)", "timeout_s": args.timeout,
            "date": time.strftime("%Y-%m-%d %H:%M:%S")}
    args.out.write_text(json.dumps({"meta": meta, "results": results}, indent=2))
    print(f"\nwrote {args.out}")


if __name__ == "__main__":
    main()
