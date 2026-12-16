#!/usr/bin/env python3
"""Race-window sweep: detection rate vs. window size for each scheduler.

  # default Linux scheduler, unpinned and pinned to one CPU (no root needed)
  python3 eval/window_sweep.py baseline --out eval/results/window-baseline.json

  # PCT configurations come from `sudo scripts/run_root.sh window`; combine:
  python3 eval/window_sweep.py report logs/latest.log \
      --baseline eval/results/window-baseline.json \
      --md eval/results/window-sweep.md --svg eval/results/window-sweep.svg

The benchmark is build/bench/window_race <window_ns>: lost_update with a
user-mode spin of window_ns between the load and the store.
"""
import argparse
import json
import math
import os
import re
import resource
import signal
import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WINDOWS_NS = [0, 100, 300, 1000, 3000, 10000, 30000, 100000]
BIN = ROOT / "build" / "bench" / "window_race"


def _child_setup(cpu):
    # RLIMIT_CORE of exactly 1 byte makes the kernel skip a piped core
    # handler (apport), which otherwise costs ~1s per crash.
    resource.setrlimit(resource.RLIMIT_CORE, (1, 1))
    if cpu is not None:
        os.sched_setaffinity(0, {cpu})


def run_once(argv, timeout, cpu=None):
    pre = lambda: _child_setup(cpu)
    p = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                         start_new_session=True, preexec_fn=pre)
    try:
        rc = p.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        p.wait()
        return "hang"
    return "ok" if rc == 0 else "crash" if rc < 0 else "error"


def cmd_baseline(args):
    cpu = os.cpu_count() - 1
    configs = {"default": None, "default-pinned": cpu}
    out = {"runs": args.runs, "windows_ns": WINDOWS_NS, "results": {}}
    for name, pin in configs.items():
        out["results"][name] = {}
        for w in WINDOWS_NS:
            t0 = time.time()
            counts = {"ok": 0, "crash": 0, "hang": 0, "error": 0}
            for _ in range(args.runs):
                counts[run_once([str(BIN), str(w)], args.timeout, pin)] += 1
            fail = counts["crash"] + counts["hang"] + counts["error"]
            out["results"][name][str(w)] = {"runs": args.runs, "fail": fail, **counts}
            print(f"{name:<16} w={w:>7}ns  fail {fail:>4}/{args.runs}  ({time.time() - t0:.1f}s)",
                  flush=True)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(out, indent=2) + "\n")


LABEL = re.compile(r"^===== (\d+)x window w=(\d+)ns (\S+): (?!exit status)")
RESULT = re.compile(r"^\[pctsched\] (\d+) runs in [\d.]+s: ok=(\d+) crash=(\d+) hang=(\d+) error=(\d+)")


def parse_log(path):
    res, cur = {}, None
    for line in Path(path).read_text(errors="replace").splitlines():
        m = LABEL.match(line)
        if m:
            cur = (m.group(3), m.group(2))
            continue
        m = RESULT.match(line)
        if m and cur:
            runs, ok, crash, hang, err = map(int, m.groups())
            res.setdefault(cur[0], {})[cur[1]] = {"runs": runs, "fail": crash + hang + err,
                                                  "ok": ok, "crash": crash, "hang": hang,
                                                  "error": err}
            cur = None
    return res


# Series in fixed order -> fixed categorical slots (default palette, light mode).
SERIES = [
    ("default", "Linux default (unpinned)", "#257de0"),
    ("default-pinned", "Linux default, one CPU", "#f47230"),
    ("pct-timer", "PCT, timer steps", "#00b894"),
    ("pct-instr", "PCT, instruction steps", "#f2a600"),
    ("pct2-instr", "PCT on 2 CPUs", "#ee7fac"),
    ("fifo2", "FIFO on 2 CPUs", "#008a17"),
]


def fmt_ns(w):
    w = int(w)
    return "~1 ns" if w == 0 else f"{w} ns" if w < 1000 else f"{w // 1000} µs"


def write_md(data, path):
    names = [s for s in SERIES if s[0] in data]
    lines = ["| window | " + " | ".join(n[1] for n in names) + " |",
             "|---|" + "---|" * len(names)]
    for w in WINDOWS_NS:
        cells = []
        for key, _, _ in names:
            r = data[key].get(str(w))
            cells.append(f"{100 * r['fail'] / r['runs']:.1f}% ({r['fail']}/{r['runs']})" if r else "-")
        lines.append(f"| {fmt_ns(w)} | " + " | ".join(cells) + " |")
    Path(path).write_text("\n".join(lines) + "\n")


def write_svg(data, path):
    W, H, L, R, T, B = 760, 420, 64, 190, 40, 56
    pw, ph = W - L - R, H - T - B
    xs = [w if w else 1 for w in WINDOWS_NS]  # 0 ns plotted at the ~1 ns position
    lx0, lx1 = math.log10(min(xs)), math.log10(max(xs))
    X = lambda w: L + (math.log10(w if w else 1) - lx0) / (lx1 - lx0) * pw
    Y = lambda pct: T + ph - pct / 100 * ph
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" '
         f'font-family="system-ui, sans-serif" font-size="12">',
         f'<rect width="{W}" height="{H}" fill="#ffffff"/>',
         f'<text x="{L}" y="22" font-size="14" font-weight="600" fill="#191919">'
         f'Bug found (% of runs) vs. race-window size</text>']
    for pct in (0, 25, 50, 75, 100):
        o.append(f'<line x1="{L}" x2="{L + pw}" y1="{Y(pct)}" y2="{Y(pct)}" stroke="#e5e5e5"/>')
        o.append(f'<text x="{L - 8}" y="{Y(pct) + 4}" text-anchor="end" fill="#666666">{pct}%</text>')
    for w in WINDOWS_NS:
        o.append(f'<text x="{X(w)}" y="{T + ph + 18}" text-anchor="middle" fill="#666666">{fmt_ns(w)}</text>')
    o.append(f'<text x="{L + pw / 2}" y="{H - 12}" text-anchor="middle" fill="#666666">'
             f'time between load and store (log scale)</text>')
    label_y = []
    for key, name, color in SERIES:
        if key not in data:
            continue
        pts = [(X(w), Y(100 * r["fail"] / r["runs"]), w, r) for w in WINDOWS_NS
               if (r := data[key].get(str(w)))]
        if not pts:
            continue
        o.append(f'<polyline fill="none" stroke="{color}" stroke-width="2" '
                 f'points="{" ".join(f"{x:.1f},{y:.1f}" for x, y, _, _ in pts)}"/>')
        for x, y, w, r in pts:
            o.append(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="4" fill="{color}" stroke="#ffffff" '
                     f'stroke-width="2"><title>{name}, window {fmt_ns(w)}: '
                     f'{r["fail"]}/{r["runs"]} runs found the bug</title></circle>')
        # Direct label at the line's end, nudged apart from earlier labels.
        ly = pts[-1][1]
        for prev in label_y:
            if abs(ly - prev) < 15:
                ly = prev + 15
        label_y.append(ly)
        o.append(f'<text x="{L + pw + 10}" y="{ly + 4:.1f}" fill="#191919">'
                 f'<tspan fill="{color}">■</tspan> {name}</text>')
    o.append("</svg>")
    Path(path).write_text("\n".join(o) + "\n")


def cmd_report(args):
    data = parse_log(args.log)
    if args.baseline and args.baseline.exists():
        data.update(json.loads(args.baseline.read_text())["results"])
    if args.md:
        write_md(data, args.md)
        print(Path(args.md).read_text(), end="")
    if args.svg:
        write_svg(data, args.svg)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("baseline")
    b.add_argument("--runs", type=int, default=300)
    b.add_argument("--timeout", type=float, default=2.0)
    b.add_argument("--out", type=Path, default=ROOT / "eval" / "results" / "window-baseline.json")
    r = sub.add_parser("report")
    r.add_argument("log", type=Path)
    r.add_argument("--baseline", type=Path, default=ROOT / "eval" / "results" / "window-baseline.json")
    r.add_argument("--md", type=Path)
    r.add_argument("--svg", type=Path)
    args = ap.parse_args()
    cmd_baseline(args) if args.cmd == "baseline" else cmd_report(args)


if __name__ == "__main__":
    main()
