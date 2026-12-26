#!/usr/bin/env python3
"""Bug hunt on current open-source code (bench/wild/, not committed).

Each target runs under pctsched for a fixed wall-clock budget per mode;
failing runs keep their trace so they can be replayed and triaged.

  python3 eval/wild.py setup             # wrappers (no root)
  sudo python3 eval/wild.py run [--only a,b] [--modes pct-d3] [--resume]
  python3 eval/wild.py report            # failure buckets per target

Targets are built with AddressSanitizer (abort_on_error=1), so memory errors
are crashes. Wrapper scripts set the environment and exec the test.
"""
import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PCTSCHED = ROOT / "build" / "pctsched"
W = ROOT / "build" / "wild"
WRAP = W / "wrap"
OUT = ROOT / "logs" / "wild"
ASAN = "abort_on_error=1:detect_leaks=0:symbolize=1:allocator_may_return_null=0"

NNG_TESTS = {  # name -> path under build/wild/nng
    "nng-aio": "src/core/aio_test", "nng-synch": "src/core/synch_test",
    "nng-reconnect": "src/core/reconnect_test", "nng-sock": "src/core/sock_test",
    "nng-message": "src/core/message_test", "nng-msgqueue": "src/core/msgqueue_test",
    "nng-lmq": "src/core/lmq_test", "nng-idhash": "src/core/idhash_test",
    "nng-pipe": "src/sp/pipe_test", "nng-device": "src/sp/device_test",
    "nng-rep": "src/sp/protocol/reqrep0/rep_test", "nng-xreq": "src/sp/protocol/reqrep0/xreq_test",
    "nng-xrep": "src/sp/protocol/reqrep0/xrep_test", "nng-pair0": "src/sp/protocol/pair0/pair0_test",
    "nng-pair1-poly": "src/sp/protocol/pair1/pair1_poly_test",
    "nng-pub": "src/sp/protocol/pubsub0/pub_test", "nng-sub": "src/sp/protocol/pubsub0/sub_test",
    "nng-xsub": "src/sp/protocol/pubsub0/xsub_test", "nng-bus": "src/sp/protocol/bus0/bus_test",
    "nng-push": "src/sp/protocol/pipeline0/push_test", "nng-pull": "src/sp/protocol/pipeline0/pull_test",
    "nng-respond": "src/sp/protocol/survey0/respond_test",
    "nng-xrespond": "src/sp/protocol/survey0/xrespond_test",
    "nng-xsurvey": "src/sp/protocol/survey0/xsurvey_test",
    "nng-platform": "src/platform/platform_test",
}
LIBEVENT_TESTS = ["thread/basic", "thread/forking", "thread/priority_inheritance",
                  "thread/conditions_simple", "thread/no_events", "thread/debug_mode_too_late_race"]

# name -> (shell body run by the wrapper, budget seconds per mode, per-run timeout)
TARGETS = {
    "thpool-lifecycle": (f"exec {W}/thpool_lifecycle 2 4 3", 300, 10),
    "thpool-lifecycle-4t": (f"exec {W}/thpool_lifecycle 4 16 3", 180, 10),
    "tp-shutdown": (f"exec {W}/tp_shutdown", 60, 20),
    "tp-heavy": (f"exec {W}/tp_heavy", 60, 20),
    "tp-thrdtest": (f"exec {W}/tp_thrdtest", 60, 20),
    "pigz": (f"cd {W}/run-pigz || exit 3\n"
             f"{ROOT}/bench/wild/pigz/pigz -p 3 -b 32 -c input > out.gz; s=$?; [ $s -eq 0 ] || exit $s\n"
             f"{ROOT}/bench/wild/pigz/pigz -d -c out.gz | cmp -s - input || exit 99", 180, 20),
}
for name, rel in NNG_TESTS.items():
    TARGETS[name] = (f"exec {W}/nng/{rel} -E", 45, 30)
for t in LIBEVENT_TESTS:
    TARGETS["libevent-" + t.split("/")[1].replace("_", "-")] = (
        f"exec {W}/libevent/bin/regress --no-fork {t}", 45, 30)

MODES = {"pct-d2": ["--depth", "2"], "pct-d3": ["--depth", "3"], "pct-2cpu": ["--depth", "3", "--cpus", "2"]}


def cmd_setup(_args):
    WRAP.mkdir(parents=True, exist_ok=True)
    run = W / "run-pigz"
    run.mkdir(exist_ok=True)
    src = ROOT / "bench" / "sctbench" / "real" / "inspect_benchmarks" / "bzip_input"
    (run / "input").write_bytes(src.read_bytes()[:300000])
    for name, (body, _, _) in TARGETS.items():
        p = WRAP / name
        p.write_text(f"#!/bin/sh\nexport ASAN_OPTIONS={ASAN}\n{body}\n")
        p.chmod(0o755)
    os.system(f"chmod -R a+rwX {W}/run-pigz")
    print(f"{len(TARGETS)} wrappers in {WRAP}")


def cell(name, mode, budget, timeout, seed):
    d = OUT / name / mode
    d.mkdir(parents=True, exist_ok=True)
    log = d / "pctsched.log"
    jp = d / "tmp.json"
    t0 = time.monotonic()
    outcomes, buckets, notes, chunk, per_run = "", {}, [], 0, None
    while time.monotonic() - t0 < budget:
        left = budget - (time.monotonic() - t0)
        n = 10 if per_run is None else max(3, min(500, int(left / per_run)))
        argv = [str(PCTSCHED), "--seed", str(seed + chunk), "--runs", str(n), "--timeout", str(timeout),
                "--trace-dir", str(d / f"traces-{chunk}"), "--json", str(jp)] + MODES[mode] + \
               ["--", str(WRAP / name)]
        jp.unlink(missing_ok=True)
        c0 = time.monotonic()
        try:
            p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               timeout=max(300, n * timeout * 2))
            out, rc = p.stdout.decode(errors="replace"), p.returncode
        except subprocess.TimeoutExpired as e:
            out, rc = (e.stdout or b"").decode(errors="replace"), "timeout"
        with open(log, "a") as f:
            f.write(f"$ {' '.join(argv)}\n{out}\n")
        if not jp.exists():
            notes.append(f"pctsched exit {rc}")
            break
        j = json.loads(jp.read_text())
        o = j.get("outcomes", "")
        outcomes += o
        for b in j.get("buckets", j.get("failures", [])) or []:
            sig = b.get("signature", "?")
            buckets[sig] = buckets.get(sig, 0) + b.get("count", 1)
        per_run = (time.monotonic() - c0) / max(1, len(o))
        chunk += 1
        if len(o) < n:
            notes.append(f"stopped after {len(o)} of {n} runs (exit {rc})")
            break
    res = {"target": name, "mode": mode, "outcomes": outcomes, "buckets": buckets,
           "wall": round(time.monotonic() - t0, 1), "notes": notes}
    (d / "result.json").write_text(json.dumps(res, indent=1))
    fails = sum(c != "." for c in outcomes)
    print(f"cell {mode:8} {name:24} runs={len(outcomes):6} fail={fails:5} "
          f"buckets={len(buckets)} wall={res['wall']}s {' '.join(notes)}", flush=True)
    for sig, c in sorted(buckets.items(), key=lambda x: -x[1])[:5]:
        print(f"     {c:5}x  {sig}", flush=True)


def cmd_run(args):
    names = args.only or list(TARGETS)
    for mode in args.modes:
        for name in names:
            if args.resume and (OUT / name / mode / "result.json").exists():
                continue
            _, budget, timeout = TARGETS[name]
            # Seed by position in TARGETS, so --only reruns a cell with the seeds
            # the full hunt used.
            cell(name, mode, budget * args.budget_scale, timeout,
                 1000 * (list(TARGETS).index(name) + 1))


def cmd_report(_args):
    for name in TARGETS:
        for mode in MODES:
            p = OUT / name / mode / "result.json"
            if not p.exists():
                continue
            r = json.loads(p.read_text())
            o = r["outcomes"]
            fails = sum(c != "." for c in o)
            print(f"{name:24} {mode:8} {fails:5}/{len(o):<6} " +
                  "; ".join(f"{c}x {s}" for s, c in sorted(r["buckets"].items(), key=lambda x: -x[1])[:3]))


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("setup")
    r = sub.add_parser("run")
    r.add_argument("--only", type=lambda s: s.split(","))
    r.add_argument("--modes", type=lambda s: s.split(","), default=list(MODES))
    r.add_argument("--resume", action="store_true")
    r.add_argument("--budget-scale", type=float, default=1.0)
    sub.add_parser("report")
    a = ap.parse_args()
    {"setup": cmd_setup, "run": cmd_run, "report": cmd_report}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
