# pctsched: PCT-style concurrency testing with sched_ext

pctsched runs an unmodified multithreaded program many times under a BPF
(sched_ext) scheduler that controls which thread runs when, using PCT's random
priorities and change points, records every scheduling decision, classifies
crashes and hangs, and replays a failing run into a core file for GDB.

**Read first:** [docs/report.md](docs/report.md) (design, evaluation, limitations).

## Requirements

Linux ≥ 6.12 with `CONFIG_SCHED_CLASS_EXT`, clang, libbpf, bpftool, cmake, a C++20
compiler; `gdb`/`gcore` for core capture. Loading the scheduler needs root.
`scripts/check_env.sh` checks all of this.

## Build

```bash
cmake -S . -B build
cmake --build build -j
(cd build && ctest)          # unit tests, no root needed
```

## Use

```bash
# 1000 runs, PCT depth 3 on the last CPU; failures saved as traces
sudo build/pctsched --runs 1000 --trace-dir traces -- ./my_program args

sudo build/pctsched --cpus 2 --runs 1000 -- ./my_program      # multi-core mode
sudo build/pctsched --replay traces/run-000004-crash.pcttrace --runs 10
sudo build/pctsched --replay traces/run-000004-crash.pcttrace --core-dir cores
gdb ./my_program cores/core-0001.<pid>

build/pcttrace info|schedule traces/run-000004-crash.pcttrace
build/pcttrace perfetto traces/run-000004-crash.pcttrace out.json   # open in ui.perfetto.dev
```

`build/pctsched --help` lists every option (depth, step source, seeds,
timeouts, JSON output, reproduction checks).

## Demo

```bash
sudo scripts/demo.sh --pause
```
Linux's scheduler runs a buggy program 1000 times and rarely (if ever) fails; pctsched finds
the bug in a few runs, shows the schedule, replays it, and opens the crash in GDB.

## Evaluation

| what | command | results |
|---|---|---|
| default-scheduler baseline | `python3 eval/baseline.py` | `eval/results/baseline-v2.json` |
| race-window sweep | `sudo scripts/run_root.sh window` | `eval/results/window-sweep.md` |
| SCTBench + corpus, 8 tools | `sudo scripts/run_root.sh phase7` | `eval/results/phase7.md` |
| real-application bugs vs rr | `sudo scripts/run_root.sh realapps` | `eval/results/realapps.md` |
| overhead (interleaved) | `sudo scripts/run_root.sh overhead` | `eval/results/overhead.md` |

`scripts/run_root.sh` runs any root step and logs it to `logs/`.

## Layout

- `bpf/`: the sched_ext scheduler (`pct.bpf.c`), shared structs, PMU spike probes
- `src/`: `pctsched` (launcher, supervisor, replay), `pcttrace`, symbolizer, hang inspector
- `bench/own_bugs/`: small pthread programs with known rare bugs, plus controls
- `bench/sctbench/`: SCTBench concurrent-software benchmarks (MIT, unmodified)
- `eval/`: experiment drivers; `eval/results/`: every result with its raw log
- `tests/`: unit tests (trace format, Perfetto export, hang inspection, launcher)
- `scripts/`: environment check, root-step runner, demo
