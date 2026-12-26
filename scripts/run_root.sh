#!/usr/bin/env bash
# Run the steps that need root, logging everything to logs/ so Claude can read
# the results from inside the sandboxed session.
#
# Run from a normal system terminal (outside the Claude app):
#   cd ~/scheduler_project && sudo scripts/run_root.sh smoke
#
# Only runs the project's own binaries from build/. It never installs or
# configures anything.
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TASK="${1:-smoke}"
LOGDIR="$ROOT/logs"
LOG="$LOGDIR/$(date +%Y%m%d-%H%M%S)-$TASK.log"
mkdir -p "$LOGDIR"

if [ "$(id -u)" -ne 0 ]; then
    echo "Needs root: sudo $0 $TASK" >&2
    exit 1
fi

# Hand the logs back to the real user so the unprivileged session can read them.
finish() {
    ln -sf "$(basename "$LOG")" "$LOGDIR/latest.log"
    if [ -n "${SUDO_USER:-}" ]; then
        chown -hR "$SUDO_USER:" "$LOGDIR" 2>/dev/null
    fi
    echo
    echo "Log written to $LOG"
}
trap finish EXIT

# Long evaluations: hold off suspend (and the lid switch) while they run; the
# lock is released when the command exits.
NOSLEEP="systemd-inhibit --what=sleep:idle:handle-lid-switch --who=run_root.sh --why=evaluation-run"

run() {  # run <label> <timeout-seconds> <command...>
    local label="$1" t="$2"; shift 2
    echo "===== $label: $* (timeout ${t}s)"
    timeout --kill-after=5 "$t" "$@"
    echo "===== $label: exit status $?"
    echo "===== sched_ext state after: $(cat /sys/kernel/sched_ext/state)"
    echo
}

{
    echo "task=$TASK date=$(date -Is) kernel=$(uname -r) user=${SUDO_USER:-root}"
    echo "sched_ext state before: $(cat /sys/kernel/sched_ext/state)"
    echo

    case "$TASK" in
    smoke)
        SMOKE="$ROOT/build/pct_smoke"
        BENCH="$ROOT/build/bench"
        run "true"        10 "$SMOKE" -- /bin/true
        run "lost_update" 10 "$SMOKE" -- "$BENCH/lost_update"
        run "toctou"      10 "$SMOKE" -- "$BENCH/toctou"
        run "spin_wait"   10 "$SMOKE" -- "$BENCH/spin_wait"
        # Many threads + forked children, all inherit SCHED_EXT.
        run "stress-ng"   20 "$SMOKE" -- stress-ng --cpu 4 --pthread 4 --timeout 3s --quiet
        ;;
    phase1)
        PCT="$ROOT/build/pctsched"
        BENCH="$ROOT/build/bench"
        # One run with the per-thread table: logical IDs, pinning, preemptions.
        run "single lost_update" 15 "$PCT" -- "$BENCH/lost_update"
        # Thread churn on one CPU: wrong_cpu and no_ctx must stay 0.
        run "stress-ng pinned"   30 "$PCT" -- stress-ng --pthread 4 --cpu 2 --timeout 3s --quiet
        # Failure rates under pinned FIFO (compare with eval/results/baseline.json).
        for prog in lost_update toctou abba_deadlock lost_wakeup order_violation double_free spin_wait; do
            run "300x $prog" 400 "$PCT" --runs 300 --timeout 1 -- "$BENCH/$prog"
        done
        # Shorter slices = more preemption points: does that change anything yet?
        run "300x lost_update slice=50us" 400 "$PCT" --runs 300 --timeout 1 --slice-us 50 -- "$BENCH/lost_update"
        ;;
    phase2)
        PCT="$ROOT/build/pctsched"
        BENCH="$ROOT/build/bench"
        TR="$LOGDIR/traces-phase2"
        rm -rf "$TR"
        mkdir -p "$TR"
        # One traced run each: tiny racy program, and real futex contention.
        run "trace lost_update"     15 "$PCT" --trace-dir "$TR/lost_update" --save all -- "$BENCH/lost_update"
        run "trace contended_mutex" 15 "$PCT" --trace-dir "$TR/contended_mutex" --save all -- "$BENCH/contended_mutex"
        # Heavy thread churn: are any events dropped or lost?
        run "trace stress-ng"       30 "$PCT" --trace-dir "$TR/stress" --save all -- stress-ng --pthread 4 --cpu 2 --timeout 3s --quiet
        # Recording cost: compare with the 0.4-0.5s per 300 runs from phase1.
        run "300x lost_wakeup traced" 400 "$PCT" --runs 300 --timeout 1 --trace-dir "$TR/lost_wakeup" -- "$BENCH/lost_wakeup"
        run "300x contended_mutex traced" 400 "$PCT" --runs 300 --timeout 2 --trace-dir "$TR/contended_300" -- "$BENCH/contended_mutex"
        ;;
    phase3)
        PCT="$ROOT/build/pctsched"
        BENCH="$ROOT/build/bench"
        TR="$LOGDIR/traces-phase3"
        rm -rf "$TR"
        mkdir -p "$TR"
        # One verbose run: priorities, steps and change points in the thread table.
        run "single lost_update d=3" 15 "$PCT" --seed 1 --depth 3 -- "$BENCH/lost_update"
        # Bug-finding rates: depth 1 = random priorities only (ablation), 2 and 3 = PCT.
        for prog in lost_update toctou order_violation double_free; do
            for d in 1 2 3; do
                run "500x $prog d=$d" 900 "$PCT" --seed 1 --depth $d --runs 500 --timeout 1 \
                    --trace-dir "$TR/$prog-d$d" -- "$BENCH/$prog"
            done
        done
        # Hang-type bugs: shorter timeout, fewer runs (every hang costs the timeout).
        for prog in abba_deadlock lost_wakeup; do
            for d in 1 2 3; do
                run "200x $prog d=$d" 900 "$PCT" --seed 1 --depth $d --runs 200 --timeout 0.5 \
                    --trace-dir "$TR/$prog-d$d" -- "$BENCH/$prog"
            done
        done
        # Timer density: does firing 4-10x more often help tiny-window bugs?
        for us in 5 2; do
            run "1000x lost_update d=3 timer=${us}us" 900 "$PCT" --seed 1 --depth 3 --runs 1000 --timeout 1 \
                --preempt-us $us --trace-dir "$TR/lost_update-d3-t$us" -- "$BENCH/lost_update"
        done
        # Controls: must never fail. spin_wait checks the starvation guard.
        run "200x spin_wait d=3"       300 "$PCT" --seed 1 --depth 3 --runs 200 --timeout 1 -- "$BENCH/spin_wait"
        run "100x contended_mutex d=3" 600 "$PCT" --seed 1 --depth 3 --runs 100 --timeout 2 -- "$BENCH/contended_mutex"
        ;;
    spike)
        # PMU feasibility probes. Loads no sched_ext scheduler.
        echo "perf_event_max_sample_rate: $(cat /proc/sys/kernel/perf_event_max_sample_rate)"
        run "pmu spike" 120 "$ROOT/build/pmu_spike"
        echo "perf kernel messages:"
        dmesg 2>/dev/null | grep -iE 'perf: |perf interrupt|NMI handler' | tail -10
        echo "perf_event_max_sample_rate after: $(cat /proc/sys/kernel/perf_event_max_sample_rate)"
        ;;
    spike2)
        # Instruction-count steps inside the PCT scheduler (timer off, so
        # every step except syscalls/creation comes from the user-mode
        # instruction counter). Compare against eval/results/phase3-v3.md.
        PCT="$ROOT/build/pctsched"
        BENCH="$ROOT/build/bench"
        TR="$LOGDIR/traces-spike2"
        rm -rf "$TR"
        mkdir -p "$TR"
        run "pmu probes (count re-check)" 120 "$ROOT/build/pmu_spike"
        run "single lost_update d=3 instr=1000" 15 "$PCT" --seed 1 --depth 3 --preempt-us 0 \
            --instr-period 1000 --verbose -- "$BENCH/lost_update"
        for period in 5000 1000; do
            for prog in lost_update toctou order_violation double_free; do
                run "500x $prog d=3 instr=$period" 900 "$PCT" --seed 1 --depth 3 --runs 500 --timeout 1 \
                    --preempt-us 0 --instr-period $period --trace-dir "$TR/$prog-i$period" -- "$BENCH/$prog"
            done
            for prog in abba_deadlock lost_wakeup; do
                run "200x $prog d=3 instr=$period" 900 "$PCT" --seed 1 --depth 3 --runs 200 --timeout 0.5 \
                    --preempt-us 0 --instr-period $period --trace-dir "$TR/$prog-i$period" -- "$BENCH/$prog"
            done
        done
        # Depth sweep on the main tiny-window bug at the finer period.
        for d in 1 2; do
            run "500x lost_update d=$d instr=1000" 900 "$PCT" --seed 1 --depth $d --runs 500 --timeout 1 \
                --preempt-us 0 --instr-period 1000 --trace-dir "$TR/lost_update-d$d-i1000" -- "$BENCH/lost_update"
        done
        # Controls: must never fail.
        run "200x spin_wait d=3 instr=1000"       300 "$PCT" --seed 1 --depth 3 --runs 200 --timeout 1 \
            --preempt-us 0 --instr-period 1000 -- "$BENCH/spin_wait"
        run "100x contended_mutex d=3 instr=1000" 600 "$PCT" --seed 1 --depth 3 --runs 100 --timeout 2 \
            --preempt-us 0 --instr-period 1000 -- "$BENCH/contended_mutex"
        echo "perf throttling messages:"
        dmesg 2>/dev/null | grep -iE 'perf: |perf interrupt' | tail -5
        echo "perf_event_max_sample_rate after: $(cat /proc/sys/kernel/perf_event_max_sample_rate)"
        ;;
    window)
        # Race-window sweep (eval/window_sweep.py makes the table and chart).
        PCT="$ROOT/build/pctsched"
        BENCH="$ROOT/build/bench"
        for w in 0 100 300 1000 3000 10000 30000 100000; do
            run "300x window w=${w}ns pct-timer" 900 "$PCT" --seed 1 --depth 3 --runs 300 --timeout 2 \
                --save none -- "$BENCH/window_race" $w
            run "300x window w=${w}ns pct-instr" 900 "$PCT" --seed 1 --depth 3 --runs 300 --timeout 2 \
                --preempt-us 0 --instr-period 1000 --save none -- "$BENCH/window_race" $w
        done
        # Redo of the Phase 3 / spike rows whose assert() oracle was compiled out.
        for prog in lost_update toctou; do
            for d in 1 2 3; do
                run "500x $prog d=$d" 900 "$PCT" --seed 1 --depth $d --runs 500 --timeout 1 \
                    --save none -- "$BENCH/$prog"
            done
            run "500x $prog d=3 instr=1000" 900 "$PCT" --seed 1 --depth 3 --runs 500 --timeout 1 \
                --preempt-us 0 --instr-period 1000 --save none -- "$BENCH/$prog"
        done
        # Crash-path speed check (RLIMIT_CORE=1 skips apport): compare with ~20s in phase3-v3.
        run "500x order_violation d=1" 900 "$PCT" --seed 1 --depth 1 --runs 500 --timeout 1 \
            --save none -- "$BENCH/order_violation"
        ;;
    phase4)
        PCT="$ROOT/build/pctsched"
        BENCH="$ROOT/build/bench"
        HT="$ROOT/build/hang_targets"
        TR="$LOGDIR/traces-phase4"
        JS="$LOGDIR/json-phase4"
        rm -rf "$TR" "$JS"
        mkdir -p "$TR" "$JS"
        # 1. Supervisor checks on deterministic failures (any depth finds them).
        for mode in deadlock lostwakeup spin sleep; do
            run "3x hang_targets $mode" 60 "$PCT" --seed 1 --runs 3 --timeout 1 \
                --trace-dir "$TR/ht-$mode" -- "$HT" $mode
        done
        # 2. k choice: median (new default) vs. largest (Phase 3) step count.
        for q in 0.5 1.0; do
            for w in 10000 100000; do
                run "300x window_race w=${w}ns q=$q" 900 "$PCT" --seed 1 --runs 300 --timeout 2 \
                    --k-quantile $q --save none --json "$JS/window-$w-q$q.json" -- "$BENCH/window_race" $w
            done
            run "500x order_violation q=$q" 900 "$PCT" --seed 1 --runs 500 --timeout 1 \
                --k-quantile $q --save none --json "$JS/order_violation-q$q.json" -- "$BENCH/order_violation"
        done
        # 3. Every benchmark at the new defaults (instruction steps, depth 3,
        #    median k, early hang detection), with failure buckets.
        for prog in lost_update toctou order_violation double_free abba_deadlock lost_wakeup; do
            run "500x $prog defaults" 900 "$PCT" --seed 1 --runs 500 --timeout 1 \
                --trace-dir "$TR/$prog" --json "$JS/$prog.json" -- "$BENCH/$prog"
        done
        run "200x spin_wait defaults"       300 "$PCT" --seed 1 --runs 200 --timeout 1 -- "$BENCH/spin_wait"
        run "100x contended_mutex defaults" 600 "$PCT" --seed 1 --runs 100 --timeout 2 -- "$BENCH/contended_mutex"
        # 4. A saved failure trace carries its bucket signature.
        f=$(ls "$TR/order_violation"/*.pcttrace 2>/dev/null | head -1)
        [ -n "$f" ] && "$ROOT/build/pcttrace" info "$f"
        ;;
    phase5)
        PCT="$ROOT/build/pctsched"
        BENCH="$ROOT/build/bench"
        HT="$ROOT/build/hang_targets"
        TR="$LOGDIR/traces-phase5"
        JS="$LOGDIR/json-phase5"
        CORES="$LOGDIR/cores-phase5"
        rm -rf "$TR" "$JS" "$CORES"
        mkdir -p "$TR" "$JS" "$CORES"
        # 1. Reproducibility: rerun 10 failing + 10 passing seeds 20x each, for
        #    per-thread counters (new default), one CPU-wide counter, and timer steps.
        for cfg in thread cpu timer; do
            case $cfg in
                thread) opts="--instr-scope thread" ;;
                cpu)    opts="--instr-scope cpu" ;;
                timer)  opts="--instr-period 0" ;;
            esac
            run "500x order_violation $cfg" 900 "$PCT" --seed 1 --runs 500 --timeout 1 $opts \
                --reproduce 20 --trace-dir "$TR/order_violation-$cfg" \
                --json "$JS/order_violation-$cfg.json" -- "$BENCH/order_violation"
            run "300x window_race w=10000ns $cfg" 900 "$PCT" --seed 1 --runs 300 --timeout 2 $opts \
                --reproduce 20 --trace-dir "$TR/window-$cfg" \
                --json "$JS/window-$cfg.json" -- "$BENCH/window_race" 10000
            run "300x window_race w=1000ns $cfg" 900 "$PCT" --seed 1 --runs 300 --timeout 2 $opts \
                --save none --json "$JS/window1us-$cfg.json" -- "$BENCH/window_race" 1000
        done
        # 2. Replay saved failures from their trace files, then capture cores.
        for d in order_violation-thread window-thread; do
            f=$(ls "$TR/$d"/*.pcttrace 2>/dev/null | head -1)
            [ -z "$f" ] && continue
            run "replay 20x $d" 300 "$PCT" --replay "$f" --runs 20 --save none
            run "replay+core $d" 300 "$PCT" --replay "$f" --runs 1 --save none --core-dir "$CORES/$d"
        done
        run "core deadlock" 120 "$PCT" --seed 1 --runs 1 --timeout 2 --core-dir "$CORES/deadlock" \
            --save none -- "$HT" deadlock
        # 3. Open each core in GDB, as a user would.
        for core in "$CORES"/*/core-*; do
            [ -e "$core" ] || continue
            case $core in
                */deadlock/*)        exe="$HT" ;;
                */order_violation-*) exe="$BENCH/order_violation" ;;
                *)                   exe="$BENCH/window_race" ;;
            esac
            echo "===== gdb $exe $core"
            gdb -q -batch -ex 'set debuginfod enabled off' -ex 'info threads' \
                -ex 'thread apply all bt 8' "$exe" "$core" 2>&1 | grep -v '^\[New LWP' | head -60
        done
        ;;
    phase6)
        PCT="$ROOT/build/pctsched"
        BENCH="$ROOT/build/bench"
        JS="$LOGDIR/json-phase6"
        rm -rf "$JS"
        mkdir -p "$JS"
        # 1. Single-CPU regression (must match phase5: ~37% and ~64%).
        run "500x order_violation 1cpu" 900 "$PCT" --seed 1 --runs 500 --timeout 1 --save none \
            -- "$BENCH/order_violation"
        run "300x window_race w=10000ns 1cpu" 900 "$PCT" --seed 1 --runs 300 --timeout 2 --save none \
            -- "$BENCH/window_race" 10000
        # 2. Race-window sweep on 2 CPUs: PCT (depth 3) and plain FIFO (depth 0).
        for w in 0 100 300 1000 3000 10000 100000; do
            run "300x window w=${w}ns pct2-instr" 900 "$PCT" --seed 1 --cpus 2 --runs 300 --timeout 2 \
                --save none -- "$BENCH/window_race" $w
            run "300x window w=${w}ns fifo2" 900 "$PCT" --seed 1 --cpus 2 --depth 0 --runs 300 --timeout 2 \
                --save none -- "$BENCH/window_race" $w
        done
        # 3. Every benchmark on 2 and 4 CPUs.
        for n in 2 4; do
            for prog in lost_update toctou order_violation double_free abba_deadlock lost_wakeup; do
                run "500x $prog ${n}cpu" 900 "$PCT" --seed 1 --cpus $n --runs 500 --timeout 1 \
                    --save none --json "$JS/$prog-${n}cpu.json" -- "$BENCH/$prog"
            done
            run "200x spin_wait ${n}cpu"       300 "$PCT" --seed 1 --cpus $n --runs 200 --timeout 1 \
                --save none -- "$BENCH/spin_wait"
            run "100x contended_mutex ${n}cpu" 600 "$PCT" --seed 1 --cpus $n --runs 100 --timeout 2 \
                --save none -- "$BENCH/contended_mutex"
        done
        # 4. Supervisor on 2 CPUs: a deadlock is still classified.
        run "3x hang_targets deadlock 2cpu" 60 "$PCT" --seed 1 --cpus 2 --runs 3 --timeout 1 \
            --save none -- "$ROOT/build/hang_targets" deadlock
        ;;
    phase7)
        # Every tool on every benchmark (SCTBench CS + own corpus); per-cell
        # JSON in logs/phase7, one "cell" line per tool x program here.
        # About 1-1.5 hours.
        rm -rf "$LOGDIR/phase7" "$LOGDIR/phase7-check"
        # 1-minute pipeline check of the root-only tools first.
        run "phase7 check" 600 python3 "$ROOT/eval/phase7.py" run --quick --out "$LOGDIR/phase7-check" \
            --tools rr-chaos,pct-d3,pct-2cpu --only lazy01_bad,deadlock01_bad,stack_bad,account_ok
        run "phase7 evaluation" 10800 $NOSLEEP python3 "$ROOT/eval/phase7.py" run
        ;;
    phase7-resume)
        # Continue an interrupted phase7 run: keeps finished cells in
        # logs/phase7, reruns missing ones and any a system suspend hit.
        run "phase7 check" 600 python3 "$ROOT/eval/phase7.py" run --quick --out "$LOGDIR/phase7-check" \
            --tools pct-d3 --only lazy01_bad,deadlock01_bad
        run "phase7 evaluation (resume)" 10800 $NOSLEEP python3 "$ROOT/eval/phase7.py" run --resume
        ;;
    overhead)
        # Per-run cost with every tool interleaved on the same programs, so a
        # power/frequency change hits all tools alike. About 6 minutes.
        rm -rf "$LOGDIR/overhead"
        run "overhead (interleaved)" 1800 $NOSLEEP python3 "$ROOT/eval/overhead.py" run
        ;;
    demo)
        # The live demo, end to end without pauses (outputs in demo/out).
        run "demo" 600 "$ROOT/scripts/demo.sh"
        ;;
    realapps|realapps-resume)
        # Real-application bugs, equal time per tool (~85 min). The user asked
        # for rr's AMD Zen workaround (SpecLockMap off, rr's own script); it is
        # reset at the end and does not survive a reboot.
        ZEN=/usr/share/doc/rr/examples/zen_workaround.py
        echo "rr Zen workaround: $(python3 "$ZEN" 2>&1 | tail -1); check: $(python3 "$ZEN" --check 2>&1 | tail -1)"
        if [ "$TASK" = realapps ]; then
            rm -rf "$LOGDIR/realapps" "$LOGDIR/realapps-check"
            run "realapps check" 900 python3 "$ROOT/eval/realapps.py" run --budget-scale 0.03 \
                --out "$LOGDIR/realapps-check" --tools rr-chaos,pct-d3,pct-2cpu
            run "realapps" 10800 $NOSLEEP python3 "$ROOT/eval/realapps.py" run
        else
            run "realapps (resume)" 10800 $NOSLEEP python3 "$ROOT/eval/realapps.py" run --resume
        fi
        echo "rr Zen workaround reset: $(python3 "$ZEN" --reset 2>&1 | tail -1)"
        ;;
    wild|wild-resume)
        # Bug hunt on current open-source code (eval/wild.py, ~2 h): 37
        # targets x 3 pctsched modes, failing runs keep their traces.
        if [ "$TASK" = wild ]; then
            rm -rf "$LOGDIR/wild" "$LOGDIR/wild-check"
            run "wild check" 900 python3 "$ROOT/eval/wild.py" run --budget-scale 0.05 \
                --only thpool-lifecycle,pigz,nng-aio,libevent-basic --modes pct-d3,pct-2cpu
            mv "$LOGDIR/wild" "$LOGDIR/wild-check"
            run "wild" 14400 $NOSLEEP python3 "$ROOT/eval/wild.py" run
        else
            run "wild (resume)" 14400 $NOSLEEP python3 "$ROOT/eval/wild.py" run --resume
        fi
        chown -R "$SUDO_USER": "$LOGDIR/wild" "$LOGDIR/wild-check" 2>/dev/null
        ;;
    stall-check)
        # Starvation-guard fix (wait-time aging), ~25 min. 1) tests/starve_burst
        # under the pre-fix build (build/stall-old, from the last commit) and
        # under the fixed build; 2) the three hunt cells that the sched_ext
        # watchdog ejected, rerun with the hunt's seeds (old logs kept aside).
        SB="$ROOT/build/starve_burst"
        run "starve_burst, pre-fix d3" 600 "$ROOT/build/stall-old/b/pctsched" \
            --depth 3 --runs 10 --timeout 20 -- "$SB"
        for m in "--depth 2" "--depth 3" "--depth 3 --cpus 2"; do
            run "starve_burst, fixed $m" 900 "$ROOT/build/pctsched" $m --runs 30 --timeout 20 -- "$SB"
        done
        rm -rf "$LOGDIR/wild-stalled-before"; mkdir -p "$LOGDIR/wild-stalled-before"
        for t in tp-heavy tp-thrdtest nng-aio; do
            [ -d "$LOGDIR/wild/$t" ] && mv "$LOGDIR/wild/$t" "$LOGDIR/wild-stalled-before/$t"
        done
        run "wild stalled cells, fixed" 1800 $NOSLEEP python3 "$ROOT/eval/wild.py" run \
            --only tp-heavy,tp-thrdtest,nng-aio
        chown -R "$SUDO_USER": "$LOGDIR/wild" "$LOGDIR/wild-stalled-before" 2>/dev/null
        ;;
    *)
        echo "unknown task '$TASK' (known: smoke, phase1, phase2, phase3, spike, spike2, window, phase4, phase5, phase6, phase7, phase7-resume, overhead, demo, realapps, realapps-resume, wild, wild-resume, stall-check)"
        exit 2
        ;;
    esac

    echo "recent sched_ext kernel messages:"
    dmesg 2>/dev/null | grep -i 'sched_ext' | tail -20
} 2>&1 | tee "$LOG"
