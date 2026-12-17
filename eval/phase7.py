#!/usr/bin/env python3
"""Phase 7 evaluation: every tool against every benchmark.

  sudo python3 eval/phase7.py run [--quick] [--tools a,b] [--only prog,...]
  python3 eval/phase7.py report [--md out.md] [--svg out.svg]

Benchmarks: the SCTBench "concurrent-software-benchmarks" set (bench/sctbench)
plus our own bug corpus. A program whose name ends in _bad or _sat (or is one of
our bug programs) has a known bug; _ok / _unsat programs and our two controls are
bug-free and serve as the false-positive and overhead check.

Tools (one "cell" = one tool on one program):
  default    the program run directly, Linux's scheduler (EEVDF), unpinned
  stress     the same, while stress-ng keeps every CPU busy
  rr-chaos   rr record --chaos (rr's randomized scheduler, single core)
  fifo       pctsched --depth 0: pinned, plain FIFO (no exploration)
  pct-d1     pctsched --depth 1: random priorities, no change points (ablation)
  pct-d2     pctsched --depth 2
  pct-d3     pctsched --depth 3 (the default configuration)
  pct-2cpu   pctsched --depth 3 --cpus 2 (Phase 6 multi-core mode)

Every cell records one character per run (. ok, C crash, H hang, E error,
S setup failure) so the report can compute rates and runs-to-first-bug.
Runs in a cell are independent (each pctsched run has its own seed), so the gaps
between consecutive failures are samples of runs-to-first-bug.
"""
import argparse
import json
import math
import os
import platform
import random
import resource
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
SCT_DIR = BUILD / "bench" / "sctbench"
OWN_DIR = BUILD / "bench"
OUT = ROOT / "logs" / "phase7"  # --out overrides
PCTSCHED = BUILD / "pctsched"

OWN_BUGGY = ["lost_update", "toctou", "abba_deadlock", "lost_wakeup", "order_violation", "double_free"]
OWN_OK = ["spin_wait", "contended_mutex"]

TOOLS = ["default", "stress", "rr-chaos", "fifo", "pct-d1", "pct-d2", "pct-d3", "pct-2cpu"]
TOOL_NAMES = {
    "default": "Linux default",
    "stress": "Linux default + stress-ng",
    "rr-chaos": "rr chaos mode",
    "fifo": "pctsched FIFO (no exploration)",
    "pct-d1": "pctsched random priorities (d=1)",
    "pct-d2": "pctsched PCT d=2",
    "pct-d3": "pctsched PCT d=3",
    "pct-2cpu": "pctsched PCT d=3, 2 CPUs",
}
PCT_ARGS = {
    "fifo": ["--depth", "0"],
    "pct-d1": ["--depth", "1"],
    "pct-d2": ["--depth", "2"],
    "pct-d3": ["--depth", "3"],
    "pct-2cpu": ["--depth", "3", "--cpus", "2"],
}

# Runs per cell and a wall-clock cap per cell (seconds), so programs that hang
# every run (each costing a timeout) cannot eat the whole budget.
RUNS = {"buggy": {"native": 2000, "rr": 300, "pct": 1000},
        "ok": {"native": 200, "rr": 50, "pct": 200}}
QUICK = {"buggy": {"native": 100, "rr": 10, "pct": 100},
         "ok": {"native": 20, "rr": 5, "pct": 20}}
CAP_S = {"native": 30.0, "rr": 45.0, "pct": 30.0}
PCT_CHUNK = 250
NATIVE_TIMEOUT = 1.0
RR_TIMEOUT = 5.0


def kind(tool):
    return "native" if tool in ("default", "stress") else "rr" if tool == "rr-chaos" else "pct"


def benchmarks():
    """[(name, path, buggy)] in a stable order: SCTBench first, then our corpus."""
    out = []
    for p in sorted(SCT_DIR.iterdir()):
        if p.is_file() and os.access(p, os.X_OK) and p.name not in ("Makefile",):
            buggy = p.name.endswith("_bad") or p.name.endswith("_sat")
            out.append((p.name, p, buggy))
    out += [(n, OWN_DIR / n, True) for n in OWN_BUGGY]
    out += [(n, OWN_DIR / n, False) for n in OWN_OK]
    return out


def _limits():
    # RLIMIT_CORE of exactly 1 byte: the kernel then skips the piped core
    # handler (apport), which otherwise costs ~1 s per crash.
    resource.setrlimit(resource.RLIMIT_CORE, (1, 1))


def run_native(argv, timeout, env=None):
    """One run; returns (char, seconds, stderr-tail)."""
    t0 = time.monotonic()
    p = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                         start_new_session=True, preexec_fn=_limits, env=env)
    try:
        _, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        _, err = p.communicate()
        return "H", time.monotonic() - t0, ""
    dt = time.monotonic() - t0
    err = err.decode(errors="replace")[-400:]
    rc = p.returncode
    if rc == 0:
        return ".", dt, err
    if rc < 0:
        return "C", dt, err
    return "E", dt, err


def run_rr(path, tmp):
    """One rr record --chaos run. rr exits with the tracee's status; a tracee
    killed by a signal shows up as a negative code or 128+sig. rr's own
    failures print '[FATAL' or 'rr:' errors and count as E (not a bug)."""
    trace = tmp / "trace"
    shutil.rmtree(trace, ignore_errors=True)
    c, dt, err = run_native(["rr", "record", "--chaos", "-o", str(trace), str(path)], RR_TIMEOUT)
    shutil.rmtree(trace, ignore_errors=True)
    if c == "E":
        if "FATAL" in err or "[ERROR" in err:
            return "S", dt, err
        if "Assertion" in err or "Bug" in err:
            return "C", dt, err
    return c, dt, err


def cell_native(name, path, tool, n, cap, log):
    chars, secs, notes = [], 0.0, []
    tmp = OUT / "rr-tmp"
    tmp.mkdir(parents=True, exist_ok=True)
    t_start = time.monotonic()
    while len(chars) < n and time.monotonic() - t_start < cap:
        if tool == "rr-chaos":
            c, dt, err = run_rr(path, tmp)
        else:
            c, dt, err = run_native([str(path)], NATIVE_TIMEOUT)
        chars.append(c)
        secs += dt
        if c in "ES" and len(notes) < 3:
            notes.append(err.strip().splitlines()[-1] if err.strip() else f"{c} with no stderr")
    return {"runs": len(chars), "seconds": round(secs, 4), "outcomes": "".join(chars),
            "notes": notes}


def cell_pct(name, path, tool, n, cap, seed, log):
    chars, secs, wall, notes = "", 0.0, 0.0, []
    jpath = OUT / "tmp.json"
    t_start = time.monotonic()
    chunk = 0
    while len(chars) < n and time.monotonic() - t_start < cap:
        runs = min(PCT_CHUNK, n - len(chars))
        argv = [str(PCTSCHED), "--seed", str(seed + chunk), "--runs", str(runs), "--timeout", "1",
                "--save", "none", "--json", str(jpath)] + PCT_ARGS[tool] + ["--", str(path)]
        jpath.unlink(missing_ok=True)
        t0 = time.monotonic()
        try:
            p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
            rc, out = p.returncode, p.stdout.decode(errors="replace")
        except subprocess.TimeoutExpired as e:
            rc, out = "timeout", (e.stdout or b"").decode(errors="replace") + "\n(killed after 600 s)"
        wall += time.monotonic() - t0
        with open(OUT / f"pctsched-{tool}-{name}.log", "a") as f:
            f.write(f"$ {' '.join(argv)}\n{out}\n")
        if not jpath.exists():
            notes.append(f"pctsched exit {rc}: {out.strip().splitlines()[-1] if out.strip() else ''}")
            break
        j = json.loads(jpath.read_text())
        chars += j.get("outcomes", "")
        secs += j["seconds"]
        if j["runs"] < runs:
            notes.append(f"pctsched stopped after {j['runs']} of {runs} runs (exit {rc})")
            break
        chunk += 1
    return {"runs": len(chars), "seconds": round(secs, 4), "wall_seconds": round(wall, 2),
            "outcomes": chars, "notes": notes}


def reproduce(name, path, seed):
    """Rerun failing seeds 10x each (pct-d3) and return pctsched's reproduce stats."""
    jpath = OUT / "tmp.json"
    jpath.unlink(missing_ok=True)
    argv = [str(PCTSCHED), "--seed", str(seed), "--runs", "300", "--timeout", "1", "--save", "none",
            "--reproduce", "10", "--reproduce-max", "10", "--json", str(jpath), "--", str(path)]
    try:
        p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=900)
    except subprocess.TimeoutExpired:
        return None
    with open(OUT / f"reproduce-{name}.log", "w") as f:
        f.write(f"$ {' '.join(argv)}\n{p.stdout.decode(errors='replace')}\n")
    if not jpath.exists():
        return None
    j = json.loads(jpath.read_text())
    return {"runs": j["runs"], "fails": j["runs"] - j["ok"], **j["reproduce"]}


def interrupted_cells(out):
    """Cells written before cells recorded their own suspend time, that a
    system suspend interrupted: their file appeared much later than the
    previous cell's, by more than the cell's own (monotonic) running time."""
    files = sorted(out.glob("*--*.json"), key=lambda f: f.stat().st_mtime)
    bad, prev = set(), None
    for f in files:
        r = json.loads(f.read_text())
        if prev is not None and "suspended_s" not in r and not f.name.startswith("reproduce--"):
            own = r.get("wall_seconds", r.get("seconds", 0))
            if f.stat().st_mtime - prev > own + 60:
                bad.add(f.name)
        prev = f.stat().st_mtime
    return bad


def cell_done(f, interrupted):
    if not f.exists():
        return False
    r = json.loads(f.read_text())
    if r is None:
        return False
    if "suspended_s" in r:
        return r["suspended_s"] < 5
    return f.name not in interrupted


def cmd_run(args):
    global OUT
    OUT = args.out
    if os.geteuid() != 0 and any(kind(t) != "native" for t in args.tools):
        sys.exit("pctsched and rr tools need root: run through scripts/run_root.sh phase7")
    OUT.mkdir(parents=True, exist_ok=True)
    budget = QUICK if args.quick else RUNS
    interrupted = interrupted_cells(OUT) if args.resume else set()
    if args.resume:
        print(f"[phase7] resuming; rerunning {len(interrupted)} cells a suspend interrupted: "
              f"{', '.join(sorted(interrupted)) or '-'}", flush=True)
    progs = [b for b in benchmarks() if not args.only or b[0] in args.only]
    print(f"[phase7] {len(progs)} programs ({sum(b[2] for b in progs)} with a known bug), "
          f"tools: {', '.join(args.tools)}", flush=True)
    if "rr-chaos" in args.tools:
        c, dt, err = run_native(["rr", "record", "--chaos", "-o", str(OUT / "rr-probe"), "/bin/true"], 20)
        shutil.rmtree(OUT / "rr-probe", ignore_errors=True)
        print(f"[phase7] rr probe: outcome {c} in {dt:.2f}s; stderr: {err.strip()[-300:] or '(none)'}",
              flush=True)
    for ti, tool in enumerate(args.tools):
        k = kind(tool)
        stress = None
        if tool == "stress":
            stress = subprocess.Popen(["stress-ng", "--cpu", "0", "--quiet"], stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL, start_new_session=True)
            time.sleep(1.0)
        t_tool = time.monotonic()
        try:
            for bi, (name, path, buggy) in enumerate(progs):
                if args.resume and cell_done(OUT / f"{tool}--{name}.json", interrupted):
                    continue
                n = budget["buggy" if buggy else "ok"][k]
                # CLOCK_MONOTONIC stops during a system suspend, wall time doesn't:
                # the difference says whether a suspend hit this cell.
                w0, m0 = time.time(), time.monotonic()
                if k == "pct":
                    seed = 1_000_000 * (ti + 1) + 1000 * bi
                    r = cell_pct(name, path, tool, n, CAP_S[k], seed, None)
                else:
                    r = cell_native(name, path, tool, n, CAP_S[k], None)
                r.update({"tool": tool, "bench": name, "buggy": buggy, "kernel": platform.release(),
                          "suspended_s": round((time.time() - w0) - (time.monotonic() - m0), 1)})
                if r["suspended_s"] >= 5:
                    r["notes"].append(f"system suspended {r['suspended_s']:.0f} s during this cell")
                (OUT / f"{tool}--{name}.json").write_text(json.dumps(r))
                fails = sum(c in "CHE" for c in r["outcomes"])
                ff = next((i + 1 for i, c in enumerate(r["outcomes"]) if c in "CHE"), "-")
                setup = r["outcomes"].count("S")
                print(f"cell {tool:9} {name:22} {'bug' if buggy else 'ok ':3} runs={r['runs']:5} "
                      f"fail={fails:5} ({100 * fails / max(1, r['runs']):5.1f}%) first={ff} "
                      f"setup_err={setup} secs={r['seconds']:.2f}"
                      + (f" notes={r['notes']}" if r["notes"] else ""), flush=True)
        finally:
            if stress:
                os.killpg(stress.pid, signal.SIGKILL)
                stress.wait()
        print(f"[phase7] tool {tool} done in {time.monotonic() - t_tool:.0f}s", flush=True)
    if args.reproduce and "pct-d3" in args.tools:
        for bi, (name, path, buggy) in enumerate(progs):
            f = OUT / f"pct-d3--{name}.json"
            if args.resume and cell_done(OUT / f"reproduce--{name}.json", set()):
                continue
            if not buggy or not f.exists():
                continue
            if not any(c in "CHE" for c in json.loads(f.read_text())["outcomes"]):
                continue
            r = reproduce(name, path, 7_000_000 + bi)
            (OUT / f"reproduce--{name}.json").write_text(json.dumps(r))
            print(f"reproduce {name:22} {r}", flush=True)
    shutil.rmtree(OUT / "rr-tmp", ignore_errors=True)
    (OUT / "tmp.json").unlink(missing_ok=True)


# ---------------------------------------------------------------- report

def wilson(k, n, z=1.96):
    if n == 0:
        return (0.0, 1.0)
    p = k / n
    d = 1 + z * z / n
    c = (p + z * z / (2 * n)) / d
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / d
    return (max(0.0, c - h), min(1.0, c + h))


def gaps(outcomes):
    """Runs-to-first-bug samples: the distance to each failure from the previous one."""
    out, last = [], 0
    for i, c in enumerate(outcomes, 1):
        if c in "CHE":
            out.append(i - last)
            last = i
    return out


def median(xs):
    s = sorted(xs)
    n = len(s)
    return s[n // 2] if n % 2 else (s[n // 2 - 1] + s[n // 2]) / 2


def boot_median_ci(xs, b=2000, rng=random.Random(7)):
    if len(xs) < 5:
        return None
    meds = sorted(median([rng.choice(xs) for _ in xs]) for _ in range(b))
    return meds[int(0.025 * b)], meds[int(0.975 * b) - 1]


def load_cells():
    cells = {}
    for f in OUT.glob("*--*.json"):
        if f.name.startswith("reproduce--"):
            continue
        r = json.loads(f.read_text())
        o = r["outcomes"]
        valid = o.replace("S", "")  # setup failures are neither pass nor fail
        r["n"] = len(valid)
        r["fails"] = sum(c in "CHE" for c in valid)
        r["crash"], r["hang"], r["err"] = valid.count("C"), valid.count("H"), valid.count("E")
        r["p"] = r["fails"] / r["n"] if r["n"] else 0.0
        r["sec_per_run"] = r["seconds"] / max(1, r["runs"])
        r["gaps"] = gaps(valid)
        cells[(r["tool"], r["bench"])] = r
    return cells


def fmt_rate(r):
    if r is None:
        return "-"
    if r["n"] == 0:
        return "n/a"
    pct = 100 * r["p"]
    s = f"{pct:.0f}%" if pct >= 10 or pct == 0 else f"{pct:.1f}%" if pct >= 0.1 else f"{pct:.2f}%"
    return f"**{s}**" if r["fails"] else s


def fmt_secs(s):
    if s is None or math.isinf(s):
        return "∞"
    if s < 1e-3:
        return f"{s * 1e6:.0f} µs"
    if s < 1:
        return f"{s * 1e3:.1f} ms"
    if s < 120:
        return f"{s:.1f} s"
    return f"{s / 60:.0f} min"


def found_within(r, t):
    """P(at least one failure within t seconds of back-to-back runs)."""
    if r is None or r["fails"] == 0 or r["n"] == 0:
        return 0.0
    runs = t / max(r["sec_per_run"], 1e-6)
    if r["p"] >= 1:
        return 1.0 if runs >= 1 else runs
    return 1 - (1 - r["p"]) ** runs


def cmd_report(args):
    global OUT
    OUT = args.out
    cells = load_cells()
    tools = [t for t in TOOLS if any(k[0] == t for k in cells)]
    progs = benchmarks()
    buggy = [b for b in progs if b[2] and any((t, b[0]) in cells for t in tools)]
    ok = [b for b in progs if not b[2] and any((t, b[0]) in cells for t in tools)]
    get = lambda t, b: cells.get((t, b))
    # A bug is "trivial" if the default scheduler hits it in at least half its runs.
    trivial = [b for b in buggy if (r := get("default", b[0])) and r["p"] >= 0.5]
    hard = [b for b in buggy if b not in trivial]
    L = []
    w = L.append
    w("## Bug-finding rate per run (fails / runs)\n")
    w("Bold = found at least once. Hang = still running after 1 s (native, rr: 5 s) or every "
      "thread blocked 50 ms in a futex (pctsched).\n")
    for title, group in (("Hard bugs (Linux default finds them in < 50% of runs)", hard),
                         ("Easy bugs (Linux default finds them in ≥ 50% of runs)", trivial)):
        w(f"### {title}\n")
        w("| program | " + " | ".join(tools) + " |")
        w("|---|" + "---|" * len(tools))
        for name, _, _ in group:
            w(f"| {name} | " + " | ".join(fmt_rate(get(t, name)) for t in tools) + " |")
        w(f"| **bugs found** | " + " | ".join(
            f"**{sum(1 for b in group if (r := get(t, b[0])) and r['fails'])}/{len(group)}**"
            for t in tools) + " |\n")

    w("## Runs and time to first bug (hard bugs)\n")
    w("Median runs-to-first-bug from the gaps between consecutive failures (bootstrap 95% CI when "
      "there are ≥ 5 failures); per-run rate with a Wilson 95% CI; expected time to the first bug "
      "= seconds per run ÷ rate. ∞ = never found.\n")
    w("| program | tool | runs | fails | rate (95% CI) | median runs to bug (95% CI) | "
      "per run | expected time to bug |")
    w("|---|---|---|---|---|---|---|---|")
    for name, _, _ in hard:
        for t in tools:
            r = get(t, name)
            if not r or not r["fails"]:
                continue
            lo, hi = wilson(r["fails"], r["n"])
            g = r["gaps"]
            ci = boot_median_ci(g)
            med = f"{median(g):g}" + (f" ({ci[0]:g}–{ci[1]:g})" if ci else "")
            w(f"| {name} | {t} | {r['n']} | {r['fails']} | {100 * r['p']:.2f}% "
              f"({100 * lo:.2f}–{100 * hi:.2f}) | {med} | {fmt_secs(r['sec_per_run'])} | "
              f"{fmt_secs(r['sec_per_run'] / r['p'])} |")
    w("")

    w("## Depth sweep (pctsched, 1 CPU)\n")
    w("| depth | hard bugs found | mean rate on hard bugs | easy bugs found |")
    w("|---|---|---|---|")
    for t, d in (("fifo", "0 (FIFO)"), ("pct-d1", "1"), ("pct-d2", "2"), ("pct-d3", "3")):
        if t not in tools:
            continue
        rs = [get(t, b[0]) for b in hard if get(t, b[0])]
        found = sum(1 for r in rs if r["fails"])
        mean = 100 * sum(r["p"] for r in rs) / max(1, len(rs))
        easy = sum(1 for b in trivial if (r := get(t, b[0])) and r["fails"])
        w(f"| {d} | {found}/{len(hard)} | {mean:.1f}% | {easy}/{len(trivial)} |")
    w("")

    reps = {f.name[len("reproduce--"):-5]: json.loads(f.read_text()) for f in OUT.glob("reproduce--*.json")}
    if reps:
        w("## Reproduction (pctsched d=3): rerun a seed 10 times\n")
        w("| program | failing seeds: same failure | failing seeds: other failure | "
          "failing seeds: passed | passing seeds: passed again |")
        w("|---|---|---|---|---|")
        for name, r in sorted(reps.items()):
            if not r:
                w(f"| {name} | (run failed) | | | |")
                continue
            ft, pt = max(1, r["fail_total"]), max(1, r["pass_total"])
            w(f"| {name} | {100 * r['fail_same'] / ft:.0f}% ({r['fail_same']}/{r['fail_total']}) | "
              f"{100 * r['fail_other'] / ft:.0f}% | {100 * r['fail_passed'] / ft:.0f}% | "
              + (f"{100 * r['pass_same'] / pt:.0f}% ({r['pass_same']}/{r['pass_total']}) |"
                 if r["pass_total"] else "– (every run failed) |"))
        w("")

    w("## Bug-free programs: false positives and per-run cost\n")
    w("Any failure here is a false alarm (or a bug in the 'ok' program). Cost = mean wall time "
      "of one run; the last row is the geometric mean slowdown against the Linux default.\n")
    w("| program | " + " | ".join(tools) + " |")
    w("|---|" + "---|" * len(tools))
    for name, _, _ in ok:
        row = []
        for t in tools:
            r = get(t, name)
            if not r:
                row.append("-")
                continue
            fp = f" ⚠ {r['fails']}/{r['n']} failed" if r["fails"] else ""
            row.append(fmt_secs(r["sec_per_run"]) + fp)
        w(f"| {name} | " + " | ".join(row) + " |")
    slow = []
    for t in tools:
        ratios = [get(t, b[0])["sec_per_run"] / get("default", b[0])["sec_per_run"] for b in ok
                  if get(t, b[0]) and get("default", b[0]) and get("default", b[0])["sec_per_run"] > 0]
        slow.append(f"{math.exp(sum(map(math.log, ratios)) / len(ratios)):.1f}×" if ratios else "-")
    w("| **slowdown (geomean)** | " + " | ".join(slow) + " |\n")

    notes = [(k, r["notes"]) for k, r in sorted(cells.items()) if r.get("notes")]
    setup = [(k, r["outcomes"].count("S")) for k, r in sorted(cells.items()) if "S" in r["outcomes"]]
    if notes or setup:
        w("## Tool errors\n")
        for (t, b), n in setup:
            w(f"- {t} / {b}: {n} runs where the tool itself failed (excluded)")
        for (t, b), n in notes:
            w(f"- {t} / {b}: {'; '.join(n)}")
        w("")

    md = "\n".join(L) + "\n"
    if args.md:
        Path(args.md).write_text(md)
    print(md)
    if args.svg:
        write_svg(cells, hard, args.svg)


SVG_SERIES = [  # validated categorical order (same as the window-sweep chart)
    ("default", "Linux default", "#257de0"),
    ("stress", "Linux default + stress-ng", "#f47230"),
    ("rr-chaos", "rr chaos mode", "#00b894"),
    ("pct-d3", "PCT d=3, 1 CPU", "#f2a600"),
    ("pct-2cpu", "PCT d=3, 2 CPUs", "#ee7fac"),
    ("pct-d1", "random priorities (d=1)", "#008a17"),
]


def write_svg(cells, hard, path):
    W, H, L, R, T, B = 760, 420, 64, 200, 40, 56
    pw, ph = W - L - R, H - T - B
    t0, t1 = 1e-3, 1e4  # 1 ms .. ~3 h of back-to-back runs
    ts = [10 ** (math.log10(t0) + i * (math.log10(t1) - math.log10(t0)) / 120) for i in range(121)]
    X = lambda t: L + (math.log10(t) - math.log10(t0)) / (math.log10(t1) - math.log10(t0)) * pw
    n = len(hard)
    Y = lambda v: T + ph - v / max(1, n) * ph
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" '
         f'font-family="system-ui, sans-serif" font-size="12">',
         f'<rect width="{W}" height="{H}" fill="#ffffff"/>',
         f'<text x="{L}" y="22" font-size="14" font-weight="600" fill="#191919">'
         f'Expected hard bugs found vs. testing time ({n} hard bugs)</text>']
    step = max(1, math.ceil(n / 5))
    for v in list(range(0, n + 1, step)) + ([n] if n % step else []):
        o.append(f'<line x1="{L}" x2="{L + pw}" y1="{Y(v):.1f}" y2="{Y(v):.1f}" stroke="#e5e5e5"/>')
        o.append(f'<text x="{L - 8}" y="{Y(v) + 4:.1f}" text-anchor="end" fill="#666666">{v}</text>')
    for t, lab in ((1e-3, "1 ms"), (1e-2, "10 ms"), (1e-1, "100 ms"), (1, "1 s"), (10, "10 s"),
                   (60, "1 min"), (600, "10 min"), (3600, "1 h")):
        o.append(f'<text x="{X(t):.1f}" y="{T + ph + 18}" text-anchor="middle" fill="#666666">{lab}</text>')
    o.append(f'<text x="{L + pw / 2}" y="{H - 12}" text-anchor="middle" fill="#666666">'
             f'time spent running the program back to back (log scale)</text>')
    label_y = []
    for key, name, color in SVG_SERIES:
        if not any(k[0] == key for k in cells):
            continue
        vals = [sum(found_within(cells.get((key, b[0])), t) for b in hard) for t in ts]
        pts = [(X(t), Y(v)) for t, v in zip(ts, vals)]
        o.append(f'<polyline fill="none" stroke="{color}" stroke-width="2" '
                 f'points="{" ".join(f"{x:.1f},{y:.1f}" for x, y in pts)}"><title>{name}: '
                 f'{vals[-1]:.1f} of {n} expected after {fmt_secs(t1)}</title></polyline>')
        ly = pts[-1][1]
        for prev in sorted(label_y):
            if abs(ly - prev) < 15:
                ly = prev + 15
        label_y.append(ly)
        o.append(f'<text x="{L + pw + 10}" y="{ly + 4:.1f}" fill="#191919">'
                 f'<tspan fill="{color}">■</tspan> {name} ({vals[-1]:.1f})</text>')
    o.append("</svg>")
    Path(path).write_text("\n".join(o) + "\n")


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--quick", action="store_true", help="few runs per cell, to test the pipeline")
    r.add_argument("--tools", type=lambda s: s.split(","), default=TOOLS)
    r.add_argument("--only", type=lambda s: s.split(","), default=None)
    r.add_argument("--no-reproduce", dest="reproduce", action="store_false")
    r.add_argument("--out", type=Path, default=OUT)
    r.add_argument("--resume", action="store_true",
                   help="keep finished cells in --out; rerun missing ones and any a suspend interrupted")
    p = sub.add_parser("report")
    p.add_argument("--out", type=Path, default=OUT)
    p.add_argument("--md", type=Path)
    p.add_argument("--svg", type=Path)
    args = ap.parse_args()
    cmd_run(args) if args.cmd == "run" else cmd_report(args)


if __name__ == "__main__":
    main()
