# pctsched: PCT-style concurrency testing with sched_ext

Status: **Phase 0** (toolchain, smoke-test scheduler, bug corpus, baseline).

## Build
```bash
scripts/check_env.sh
cmake -S . -B build
cmake --build build -j
```

## Phase 0 smoke test (needs root)
```bash
sudo ./build/pct_smoke -- ./build/bench/lost_update
```
Expected: `sched_ext state = enabled` while running, `tasks enabled under SCHED_EXT` > 0,
`exit kind = UNREG (normal unload)`, state back to `disabled`, then `PASS`.

## Baseline failure rates (default scheduler)
```bash
python3 eval/baseline.py --runs 2000
```

## Layout
- `bpf/`: BPF scheduler sources (`vmlinux.h` generated from this kernel's BTF)
- `src/`: userspace loader/supervisor (C++20, libbpf)
- `bench/own_bugs/`: small pthread programs with known, rare concurrency bugs
- `eval/`: experiment scripts and results
