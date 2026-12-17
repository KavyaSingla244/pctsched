#!/usr/bin/env python3
"""Overhead measured fairly: every tool interleaved on the same programs.

Phase 7's per-run costs came from cells measured minutes or hours apart, and
the machine's power/frequency state changed in between (1.9 vs 4.4 ms for the
same work). Here each round runs a batch of every tool back to back on one
program, in a shuffled order, so any drift hits all tools alike; slowdowns are
computed per round against the same round's Linux-default batch.

Cost of a batch = wall time of the whole batch / runs, setup included (for
pctsched: loading the BPF scheduler and calibration), i.e. what a tester pays
per run. For pctsched the time spent inside runs is reported too.

  sudo python3 eval/overhead.py run     (via scripts/run_root.sh overhead)
  python3 eval/overhead.py report [--md out.md]
"""
import argparse
import glob
import json
import math
import os
import random
import signal
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import phase7  # noqa: E402  (shared runners and paths)

ROOT = phase7.ROOT
OUT = ROOT / "logs" / "overhead"
# Bug-free programs: the SCTBench ones run ~1 ms (harness cost dominates), the
# last ones do real work (contended_mutex ~25 ms, spin_wait busy-waits).
PROGRAMS = ["account_ok", "din_phil7_unsat", "fsbench_ok", "indexer_ok", "micro_10_ok",
            "stateful20_ok", "spin_wait", "contended_mutex"]
TOOLS = ["default", "stress", "rr-chaos", "fifo", "pct-d3", "pct-2cpu"]
ROUNDS = 5
BATCH = {"native": 100, "rr": 20, "pct": 100}


def path_of(name):
    return {n: p for n, p, _ in phase7.benchmarks()}[name]


def power_state():
    def rd(p):
        try:
            return Path(p).read_text().strip()
        except OSError:
            return "?"
    freqs = [int(rd(f)) for f in glob.glob("/sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_cur_freq")
             if rd(f).isdigit()]
    return {"ac": rd("/sys/class/power_supply/ACAD/online"),
            "governor": rd("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"),
            "epp": rd("/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference"),
            "mean_mhz": round(sum(freqs) / len(freqs) / 1000) if freqs else None}


def batch(tool, path, n, seed):
    """Run n runs of one tool; return (wall seconds, in-run seconds, failures)."""
    k = phase7.kind(tool)
    t0 = time.monotonic()
    if k == "pct":
        jp = OUT / "tmp.json"
        jp.unlink(missing_ok=True)
        argv = [str(phase7.PCTSCHED), "--seed", str(seed), "--runs", str(n), "--timeout", "1",
                "--save", "none", "--json", str(jp)] + phase7.PCT_ARGS[tool] + ["--", str(path)]
        subprocess.run(argv, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=300)
        wall = time.monotonic() - t0
        if not jp.exists():
            return wall, None, None
        j = json.loads(jp.read_text())
        return wall, j["seconds"], j["runs"] - j["ok"]
    stress = None
    if tool == "stress":
        stress = subprocess.Popen(["stress-ng", "--cpu", "0", "--quiet"], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL, start_new_session=True)
        time.sleep(0.5)
        t0 = time.monotonic()  # the load's start-up is not part of the program's cost
    try:
        fails, inrun = 0, 0.0
        tmp = OUT / "rr-tmp"
        tmp.mkdir(parents=True, exist_ok=True)
        for _ in range(n):
            if tool == "rr-chaos":
                c, dt, _ = phase7.run_rr(path, tmp)
            else:
                c, dt, _ = phase7.run_native([str(path)], phase7.NATIVE_TIMEOUT)
            fails += c in "CHE"
            inrun += dt
        return time.monotonic() - t0, inrun, fails
    finally:
        if stress:
            os.killpg(stress.pid, signal.SIGKILL)
            stress.wait()


def cmd_run(args):
    if os.geteuid() != 0:
        sys.exit("needs root (pctsched, rr): run through scripts/run_root.sh overhead")
    OUT.mkdir(parents=True, exist_ok=True)
    rng = random.Random(42)
    rows = []
    for rnd in range(1, args.rounds + 1):
        for pi, prog in enumerate(PROGRAMS):
            order = TOOLS[:]
            rng.shuffle(order)
            ps = power_state()
            for tool in order:
                n = BATCH[phase7.kind(tool)]
                wall, inrun, fails = batch(tool, path_of(prog), n, 9_000_000 + 1000 * rnd + pi)
                row = {"round": rnd, "program": prog, "tool": tool, "runs": n, "wall": round(wall, 4),
                       "inrun": None if inrun is None else round(inrun, 4), "fails": fails, **ps}
                rows.append(row)
                print(f"round {rnd} {prog:16} {tool:9} {1000 * wall / n:8.2f} ms/run"
                      + (f" (in runs {1000 * inrun / n:.2f})" if inrun is not None else "")
                      + f" fails={fails} ac={ps['ac']} {ps['mean_mhz']} MHz", flush=True)
        (OUT / "overhead.json").write_text(json.dumps(rows))
    (OUT / "tmp.json").unlink(missing_ok=True)
    import shutil
    shutil.rmtree(OUT / "rr-tmp", ignore_errors=True)


def median(xs):
    s = sorted(xs)
    return s[len(s) // 2] if len(s) % 2 else (s[len(s) // 2 - 1] + s[len(s) // 2]) / 2


def cmd_report(args):
    rows = json.loads(Path(args.data).read_text())
    progs = [p for p in PROGRAMS if any(r["program"] == p for r in rows)]
    tools = [t for t in TOOLS if any(r["tool"] == t for r in rows)]
    cost = {}   # (prog, tool) -> [ms per run per round]
    ratio = {}  # (prog, tool) -> [slowdown vs default, same round]
    for r in rows:
        cost.setdefault((r["program"], r["tool"]), []).append(1000 * r["wall"] / r["runs"])
    base = {(r["program"], r["round"]): r["wall"] / r["runs"] for r in rows if r["tool"] == "default"}
    for r in rows:
        b = base.get((r["program"], r["round"]))
        if b:
            ratio.setdefault((r["program"], r["tool"]), []).append((r["wall"] / r["runs"]) / b)
    L = ["## Per-run cost, tools interleaved (median over rounds, ms per run, setup included)\n",
         "| program | " + " | ".join(tools) + " |", "|---|" + "---|" * len(tools)]
    for p in progs:
        L.append(f"| {p} | " + " | ".join(
            f"{median(cost[(p, t)]):.2f}" if (p, t) in cost else "-" for t in tools) + " |")
    L += ["", "## Slowdown vs Linux default (same round; median, range over rounds)\n",
          "| program | " + " | ".join(tools) + " |", "|---|" + "---|" * len(tools)]
    for p in progs:
        L.append(f"| {p} | " + " | ".join(
            f"{median(ratio[(p, t)]):.2f}× ({min(ratio[(p, t)]):.2f}–{max(ratio[(p, t)]):.2f})"
            if (p, t) in ratio else "-" for t in tools) + " |")
    geo = []
    for t in tools:
        meds = [median(ratio[(p, t)]) for p in progs if (p, t) in ratio]
        geo.append(f"**{math.exp(sum(map(math.log, meds)) / len(meds)):.2f}×**" if meds else "-")
    L.append("| **geomean** | " + " | ".join(geo) + " |")
    inrun = [(r["program"], r["tool"], 1000 * r["inrun"] / r["runs"], 1000 * r["wall"] / r["runs"])
             for r in rows if phase7.kind(r["tool"]) == "pct" and r["inrun"] is not None]
    if inrun:
        L += ["", "## pctsched: time inside runs vs setup (median ms per run)\n",
              "| program | tool | in runs | whole batch | setup share |", "|---|---|---|---|---|"]
        for p in progs:
            for t in tools:
                xs = [(i, w) for pp, tt, i, w in inrun if pp == p and tt == t]
                if xs:
                    i, w = median([x[0] for x in xs]), median([x[1] for x in xs])
                    L.append(f"| {p} | {t} | {i:.2f} | {w:.2f} | {100 * (1 - i / w):.0f}% |")
    fails = [r for r in rows if r["fails"]]
    states = sorted({(r["ac"], r["governor"], r["epp"]) for r in rows})
    mhz = [r["mean_mhz"] for r in rows if r["mean_mhz"]]
    L += ["", f"Power state during the run: {states}; mean CPU clock "
          f"{min(mhz)}–{max(mhz)} MHz (sampled before each program's batch)." if mhz else "",
          f"Failures in bug-free programs: {len(fails)} batches "
          + ", ".join(f"{r['tool']}/{r['program']} r{r['round']}: {r['fails']}" for r in fails)]
    md = "\n".join(L) + "\n"
    if args.md:
        Path(args.md).write_text(md)
    print(md)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--rounds", type=int, default=ROUNDS)
    p = sub.add_parser("report")
    p.add_argument("--data", default=str(OUT / "overhead.json"))
    p.add_argument("--md", type=Path)
    args = ap.parse_args()
    cmd_run(args) if args.cmd == "run" else cmd_report(args)


if __name__ == "__main__":
    main()
