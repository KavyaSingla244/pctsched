#!/usr/bin/env python3
"""Turn a scripts/run_root.sh log into a markdown table of pctsched results.

  python3 eval/summarize_log.py logs/latest.log > eval/results/phase3-v3.md
"""
import re
import sys

log = open(sys.argv[1] if len(sys.argv) > 1 else "logs/latest.log").read()
print(f"# {log.splitlines()[0]}\n")
print("| experiment | runs | crash | hang | fail % | first fail | k | steps/run | timer | create | instr | starved | secs |")
print("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
for block in log.split("===== ")[1:]:
    head = block.split("\n", 1)[0]
    if "exit status" in head or "state after" in head:
        continue
    name = re.sub(r"\s*:.*", "", head)
    r = re.search(r"(\d+) runs in ([\d.]+)s: ok=(\d+) crash=(\d+) hang=(\d+)", block)
    if not r:
        print(f"| {name} | (no result) |||||||||||")
        continue
    g = lambda pat: (m.group(1) if (m := re.search(pat, block)) else "-")
    n, ok = int(r[1]), int(r[3])
    first = g(r"first failure at run (-?\d+)")
    print(f"| {name} | {n} | {r[4]} | {r[5]} | {100 * (n - ok) / n:.1f}% | "
          f"{first if first != '-1' else '-'} | {g(r'calibrated k=(\d+)')} | "
          f"{g(r'steps ([\d.]+) \(timer')} | {g(r'\(timer ([\d.]+)\)')} | "
          f"{g(r'thread-creation steps ([\d.]+)')} | {g(r'instruction steps ([\d.]+)')} | "
          f"{g(r'starvation demotions (\d+)')} | {r[2]} |")
