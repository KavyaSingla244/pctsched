#!/usr/bin/env python3
"""Validate a pcttrace Perfetto export: parses as JSON, slices are well formed,
and run slices on one track never overlap (one CPU = one runner at a time)."""
import json
import sys

doc = json.load(open(sys.argv[1]))
evs = doc["traceEvents"]
slices = [e for e in evs if e["ph"] == "X"]
assert slices, "no slices"
for e in slices:
    assert e["dur"] >= 0, e
runs = sorted((e["ts"], e["ts"] + e["dur"], e["tid"]) for e in slices if e["cat"] == "sched")
for (s1, e1, t1), (s2, e2, t2) in zip(runs, runs[1:]):
    assert s2 >= e1 - 1e-6, f"run slices overlap on the single CPU: {t1}@{s1}-{e1} vs {t2}@{s2}"
names = {e["args"]["name"] for e in evs if e["ph"] == "M" and e["name"] == "thread_name"}
print(f"perfetto JSON OK: {len(evs)} events, {len(runs)} run slices, threads: {sorted(names)}")
