#!/usr/bin/env python3
"""Real-application bugs: pctsched vs rr --chaos (and Linux's scheduler) at equal time.

Programs (SCTBench's real-application set, bench/sctbench/real): aget, pbzip2,
StringBuffer (JDK 1.4 port), SafeStack, qsort_mt, plus bzip2smp as a bug-free
control. Every tool gets the same wall-clock budget per program, because a run
costs very different amounts under each tool (rr records every run).

  sudo python3 eval/realapps.py run [--resume]   (via scripts/run_root.sh realapps)
  python3 eval/realapps.py report [--md out.md]
"""
import argparse
import json
import math
import os
import platform
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import phase7  # noqa: E402  (shared runners)

ROOT = phase7.ROOT
WRAP = ROOT / "build" / "bench" / "real" / "wrap"
OUT = ROOT / "logs" / "realapps"

# name: (has a known bug, time budget per tool in seconds, per-run timeout in seconds)
PROGRAMS = {
    "aget":         (True, 120, 3),
    "stringbuffer": (True, 120, 3),
    "safestack":    (True, 120, 3),
    "qsort_mt":     (True, 120, 3),
    "pbzip2":       (True, 300, 5),   # ~1 s per run (a 1 s timed wait inside pbzip2)
    "bzip2smp":     (False, 30, 5),
}
TOOLS = ["default", "stress", "rr-chaos", "pct-d2", "pct-d3", "pct-2cpu"]
NAMES = {"default": "Linux default", "stress": "Linux + stress-ng", "rr-chaos": "rr --chaos",
         "pct-d2": "pctsched d=2", "pct-d3": "pctsched d=3", "pct-2cpu": "pctsched d=3, 2 CPUs"}
PCT_ARGS = {"pct-d2": ["--depth", "2"], "pct-d3": ["--depth", "3"],
            "pct-2cpu": ["--depth", "3", "--cpus", "2"]}


REAL = ROOT / "bench" / "sctbench" / "real"
BIN = ROOT / "build" / "bench" / "real"
# Each program runs from its own folder with its input files; the wrapper execs
# into the program, so the traced process is the program itself.
SETUP = {
    "aget": ("run-aget", [REAL / "conc-bugs/aget-bug2/aget-devel/0", REAL / "conc-bugs/aget-bug2/aget-devel/17573"],
             "rm -f dl.txt dl.txt-aget*.log && exec {bin}/aget -l dl.txt http://www.gnu.org/licenses/gpl.txt"),
    "pbzip2": ("run-pbzip2", [REAL / "conc-bugs/pbzip2-0.9.4/test.tar"],
               "exec {bin}/pbzip2 -k -f -p2 -1 -b1 test.tar"),
    "bzip2smp": ("run-bzip2smp", [REAL / "inspect_benchmarks/bzip_input"],
                 "exec {bin}/bzip2smp --no-ht -1 -p2 bzip_input out.bz2"),
    "qsort_mt": (None, [], "exec {bin}/qsort_mt -n 32 -f 4 -h 2 -v"),
    "stringbuffer": (None, [], "exec {bin}/stringbuffer"),
    "safestack": (None, [], "exec {bin}/safestack"),
}


def ensure_wrappers():
    WRAP.mkdir(parents=True, exist_ok=True)
    for prog, (rundir, files, cmd) in SETUP.items():
        line = cmd.format(bin=BIN)
        if rundir:
            d = BIN / rundir
            d.mkdir(exist_ok=True)
            for f in files:
                shutil.copy2(f, d / f.name)
            line = f"cd {d} && {line}"
        w = WRAP / prog
        w.write_text(f"#!/bin/sh\n{line}\n")
        w.chmod(0o755)


def kind(tool):
    return "pct" if tool.startswith("pct") else "rr" if tool == "rr-chaos" else "native"


def cell_native(tool, prog, budget, timeout):
    """Run back to back until the budget is spent; per-run end times kept."""
    chars, ends, notes = [], [], []
    tmp = OUT / "rr-tmp"
    tmp.mkdir(parents=True, exist_ok=True)
    t0 = time.monotonic()
    while time.monotonic() - t0 < budget:
        if tool == "rr-chaos":
            trace = tmp / "trace"
            shutil.rmtree(trace, ignore_errors=True)
            c, _, err = phase7.run_native(["rr", "record", "--chaos", "-o", str(trace), str(WRAP / prog)],
                                          timeout * 4)
            shutil.rmtree(trace, ignore_errors=True)
            if c == "E" and ("FATAL" in err or "[ERROR" in err):
                c = "S"
            elif c == "E" and "Assertion" in err:
                c = "C"
        else:
            c, _, err = phase7.run_native([str(WRAP / prog)], timeout)
        chars.append(c)
        ends.append(round(time.monotonic() - t0, 3))
        if c in "ES" and len(notes) < 3:
            notes.append(err.strip().splitlines()[-1][:200] if err.strip() else f"{c} without stderr")
    return {"outcomes": "".join(chars), "ends": ends, "wall": round(time.monotonic() - t0, 3),
            "notes": notes}


def cell_pct(tool, prog, budget, timeout, seed):
    """pctsched in chunks sized to the remaining budget; setup time counts."""
    chars, ends, notes = "", [], []
    jp = OUT / "tmp.json"
    t0 = time.monotonic()
    per_run, chunk_i = None, 0
    while time.monotonic() - t0 < budget:
        left = budget - (time.monotonic() - t0)
        n = 20 if per_run is None else max(5, min(1000, int(left / per_run)))
        argv = [str(phase7.PCTSCHED), "--seed", str(seed + chunk_i), "--runs", str(n), "--timeout",
                str(timeout), "--save", "none", "--json", str(jp)] + PCT_ARGS[tool] + ["--", str(WRAP / prog)]
        jp.unlink(missing_ok=True)
        c0 = time.monotonic()
        try:
            p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               timeout=max(120, n * timeout * 2))
            out, rc = p.stdout.decode(errors="replace"), p.returncode
        except subprocess.TimeoutExpired as e:
            out, rc = (e.stdout or b"").decode(errors="replace"), "timeout"
        c1 = time.monotonic()
        with open(OUT / f"pctsched-{tool}-{prog}.log", "a") as f:
            f.write(f"$ {' '.join(argv)}\n{out}\n")
        if not jp.exists():
            notes.append(f"pctsched exit {rc}: {out.strip().splitlines()[-1] if out.strip() else ''}")
            break
        o = json.loads(jp.read_text()).get("outcomes", "")
        # Spread the chunk's wall time (setup included) evenly over its runs.
        for i in range(len(o)):
            ends.append(round(c0 - t0 + (c1 - c0) * (i + 1) / max(1, len(o)), 3))
        chars += o
        per_run = (c1 - c0) / max(1, len(o))
        chunk_i += 1
        if len(o) < n:
            notes.append(f"pctsched stopped after {len(o)} of {n} runs (exit {rc})")
            break
    return {"outcomes": chars, "ends": ends, "wall": round(time.monotonic() - t0, 3), "notes": notes}


def cmd_run(args):
    if os.geteuid() != 0:
        sys.exit("needs root (pctsched, rr): run through scripts/run_root.sh realapps")
    global OUT
    OUT = args.out
    OUT.mkdir(parents=True, exist_ok=True)
    ensure_wrappers()
    print(f"[realapps] tools {', '.join(args.tools)}; programs {', '.join(PROGRAMS)}", flush=True)
    for ti, tool in enumerate(args.tools):
        stress = None
        if tool == "stress":
            stress = subprocess.Popen(["stress-ng", "--cpu", "0", "--quiet"], stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL, start_new_session=True)
            time.sleep(1.0)
        try:
            for pi, (prog, (buggy, budget, timeout)) in enumerate(PROGRAMS.items()):
                f = OUT / f"{tool}--{prog}.json"
                if args.resume and f.exists() and json.loads(f.read_text()).get("suspended_s", 99) < 5:
                    continue
                budget = budget * args.budget_scale
                w0, m0 = time.time(), time.monotonic()
                if kind(tool) == "pct":
                    r = cell_pct(tool, prog, budget, timeout, 5_000_000 + 10_000 * ti + 100 * pi)
                else:
                    r = cell_native(tool, prog, budget, timeout)
                r.update({"tool": tool, "program": prog, "buggy": buggy, "budget": budget,
                          "kernel": platform.release(),
                          "suspended_s": round((time.time() - w0) - (time.monotonic() - m0), 1)})
                f.write_text(json.dumps(r))
                o = r["outcomes"]
                fails = sum(c in "CHE" for c in o)
                first = next((r["ends"][i] for i, c in enumerate(o) if c in "CHE"), None)
                print(f"cell {tool:9} {prog:13} runs={len(o):6} fail={fails:6} "
                      f"({100 * fails / max(1, len(o)):5.1f}%) first_at={first if first is not None else '-'}s "
                      f"setup_err={o.count('S')} wall={r['wall']:.0f}s"
                      + (f" notes={r['notes']}" if r["notes"] else ""), flush=True)
        finally:
            if stress:
                os.killpg(stress.pid, signal.SIGKILL)
                stress.wait()
    shutil.rmtree(OUT / "rr-tmp", ignore_errors=True)
    (OUT / "tmp.json").unlink(missing_ok=True)


def cmd_report(args):
    cells = {}
    for f in Path(args.data).glob("*--*.json"):
        r = json.loads(f.read_text())
        cells[(r["tool"], r["program"])] = r
    tools = [t for t in TOOLS if any(k[0] == t for k in cells)]
    progs = [p for p in PROGRAMS if any(k[1] == p for k in cells)]
    L = ["## Equal-time comparison on real-application bugs\n",
         "Each cell: failures / runs within the same time budget (2 min; pbzip2 5 min; "
         "bzip2smp 30 s), then the time of the first failure. Bold = found.\n",
         "| program | " + " | ".join(NAMES[t] for t in tools) + " |", "|---|" + "---|" * len(tools)]
    for p in progs:
        row = []
        for t in tools:
            r = cells.get((t, p))
            if not r:
                row.append("-")
                continue
            o = r["outcomes"].replace("S", "")
            fails = sum(c in "CHE" for c in o)
            first = next((r["ends"][i] for i, c in enumerate(r["outcomes"]) if c in "CHE"), None)
            pct = 100 * fails / max(1, len(o))
            s = f"{fails}/{len(o)} ({pct:.1f}%)" if pct >= 1 or pct == 0 else f"{fails}/{len(o)} ({pct:.2g}%)"
            if fails:
                s = f"**{s}**, first at {first:.1f} s"
            elif not PROGRAMS[p][0]:
                s = f"{s} ✓"
            row.append(s)
        L.append(f"| {p} | " + " | ".join(row) + " |")
    L.append("| **bugs found (of 5)** | " + " | ".join(
        f"**{sum(1 for p in progs if PROGRAMS[p][0] and (r := cells.get((t, p))) and any(c in 'CHE' for c in r['outcomes']))}**"
        for t in tools) + " |")
    L += ["", "## Runs per second (throughput within the budget)\n",
          "| program | " + " | ".join(NAMES[t] for t in tools) + " |", "|---|" + "---|" * len(tools)]
    for p in progs:
        L.append(f"| {p} | " + " | ".join(
            f"{len(r['outcomes']) / r['wall']:.1f}" if (r := cells.get((t, p))) and r["wall"] else "-"
            for t in tools) + " |")
    notes = [(k, r) for k, r in sorted(cells.items()) if r.get("notes") or "S" in r["outcomes"]
             or r.get("suspended_s", 0) >= 5]
    if notes:
        L += ["", "## Tool errors and interruptions\n"]
        for (t, p), r in notes:
            L.append(f"- {t} / {p}: {r['outcomes'].count('S')} tool-failed runs; "
                     f"suspended {r.get('suspended_s', 0)} s; {'; '.join(r.get('notes', []))}")
    md = "\n".join(L) + "\n"
    if args.md:
        Path(args.md).write_text(md)
    print(md)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--tools", type=lambda s: s.split(","), default=TOOLS)
    r.add_argument("--resume", action="store_true")
    r.add_argument("--out", type=Path, default=OUT)
    r.add_argument("--budget-scale", type=float, default=1.0, help="e.g. 0.05 for a quick check")
    p = sub.add_parser("report")
    p.add_argument("--data", default=str(OUT))
    p.add_argument("--md", type=Path)
    args = ap.parse_args()
    cmd_run(args) if args.cmd == "run" else cmd_report(args)


if __name__ == "__main__":
    main()
