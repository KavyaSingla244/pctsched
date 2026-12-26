"""ThreadSanitizer on the same targets as phase7 (SCTBench + corpus) and realapps.

TSan answers a different question from a schedule explorer. It reports a data
race (or a lock-order inversion) when two unsynchronised accesses happen in one
run, even if the unlucky order never occurs. So the useful comparison is per
bug: does TSan warn, and does the warning point at the bug?

Each program runs RUNS times natively from the TSan build (build-tsan, made with
-fsanitize=thread; see the docstring of main). Per run we record:
  * TSan warned (any "WARNING: ThreadSanitizer"), and the report SUMMARY lines;
  * the program's own oracle: crash, non-zero exit or hang, as in phase7.
Bug-free programs measure false alarms. No root needed.

Every run is started under `setarch -R` (ASLR off for that process): with the
high mmap randomisation of recent kernels, TSan otherwise aborts most runs at
start-up with "FATAL: ThreadSanitizer: unexpected memory mapping". A run that
still hits a TSan FATAL is recorded as "S" (setup failure), never as a bug.

  cmake -S . -B build-tsan -DPCT_BUILD_BPF=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_C_FLAGS=-fsanitize=thread -DCMAKE_CXX_FLAGS=-fsanitize=thread \
      -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread && cmake --build build-tsan -j
  python3 eval/tsan.py run       # ~10 min
  python3 eval/tsan.py report    # markdown to stdout
"""
import json
import os
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import phase7  # noqa: E402
import realapps  # noqa: E402

ROOT = phase7.ROOT
TB = ROOT / "build-tsan" / "bench"
OUT = ROOT / "logs" / "tsan"
RUNS = 30
TIMEOUT = 20.0
TSAN_OPTIONS = "halt_on_error=0:exitcode=0:second_deadlock_stack=1:report_signal_unsafe=0"


def targets():
    """[(name, argv-or-shell, cwd, buggy, group)]"""
    out = []
    for name, path, buggy in phase7.benchmarks():
        rel = path.relative_to(phase7.BUILD / "bench")
        out.append((name, [str(TB / rel)], None, buggy, "bench"))
    real = TB / "real"
    for prog, (rundir, files, cmd) in realapps.SETUP.items():
        cwd = None
        if rundir:
            cwd = OUT / "run" / rundir
            cwd.mkdir(parents=True, exist_ok=True)
            for f in files:
                shutil.copy2(f, cwd / f.name)
        out.append((prog, ["/bin/sh", "-c", cmd.format(bin=real)], cwd,
                    realapps.PROGRAMS[prog][0], "real"))
    return out


def one_run(argv, cwd):
    env = dict(os.environ, TSAN_OPTIONS=TSAN_OPTIONS)
    t0 = time.monotonic()
    p = subprocess.Popen(["setarch", "-R"] + argv, cwd=cwd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                         start_new_session=True, preexec_fn=phase7._limits, env=env)
    try:
        _, err = p.communicate(timeout=TIMEOUT)
        rc = p.returncode
        oc = "." if rc == 0 else ("C" if rc < 0 else "E")
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        _, err = p.communicate()
        oc = "H"
    err = err.decode(errors="replace")
    if "FATAL: ThreadSanitizer" in err:
        oc = "S"
    sums = sorted({l.split("SUMMARY: ThreadSanitizer: ", 1)[1].strip()
                   for l in err.splitlines() if "SUMMARY: ThreadSanitizer:" in l})
    return oc, "WARNING: ThreadSanitizer" in err, sums, time.monotonic() - t0


def cmd_run():
    OUT.mkdir(parents=True, exist_ok=True)
    for name, argv, cwd, buggy, group in targets():
        f = OUT / f"{name}.json"
        if f.exists():
            continue
        outcomes, warned, sums, secs = "", 0, {}, 0.0
        for _ in range(RUNS):
            oc, w, s, dt = one_run(argv, cwd)
            outcomes += oc
            warned += w
            secs += dt
            for x in s:
                sums[x] = sums.get(x, 0) + 1
        r = {"name": name, "group": group, "buggy": buggy, "runs": RUNS, "outcomes": outcomes,
             "warned": warned, "summaries": sums, "seconds": round(secs, 2)}
        f.write_text(json.dumps(r, indent=1))
        print(f"{name:28} {'bug' if buggy else 'ok ':3} warned {warned:2}/{RUNS}  "
              f"failed {sum(c not in '.S' for c in outcomes):2}/{RUNS}  setup-failed "
              f"{outcomes.count('S')}  {len(sums)} distinct", flush=True)


def cmd_report():
    rows = [json.loads(p.read_text()) for p in sorted(OUT.glob("*.json"))]
    by = {r["name"]: r for r in rows}
    for title, sel in (("Bugs", lambda r: r["buggy"]), ("Bug-free programs", lambda r: not r["buggy"])):
        print(f"\n### {title}\n")
        print("| program | TSan warned (runs) | program failed (runs) | TSan report summaries |")
        print("|---|---|---|---|")
        for r in sorted((r for r in rows if sel(r)), key=lambda r: (r["group"], r["name"])):
            fails = sum(c not in ".S" for c in r["outcomes"])
            s = "; ".join(f"{k} ({v})" for k, v in sorted(r["summaries"].items(), key=lambda x: -x[1])[:3])
            print(f"| {r['name']} | {r['warned']}/{r['runs']} | {fails}/{r['runs']} | {s} |")
    (OUT / "all.json").write_text(json.dumps(by, indent=1))


if __name__ == "__main__":
    {"run": cmd_run, "report": cmd_report}[sys.argv[1]]()
