#!/usr/bin/env bash
# Live demo, five acts, about one minute without pauses:
#   1. Linux's scheduler runs a buggy program 1000 times and (almost) never sees the bug.
#   2. pctsched finds it within a few runs.
#   3. The failing run's schedule, as text and as a Perfetto timeline.
#   4. Replaying that run from its trace fails the same way every time.
#   5. A replay stopped at the crash, opened in GDB: the exact line and state.
#
#   cd ~/scheduler_project && sudo scripts/demo.sh [--pause] [--program NAME]
#
# --pause waits for Enter between acts (for presenting). Outputs go to demo/out/.
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PCT="$ROOT/build/pctsched"
TRACE_TOOL="$ROOT/build/pcttrace"
PROG=order_violation
PAUSE=0
while [ $# -gt 0 ]; do
    case "$1" in
        --pause) PAUSE=1 ;;
        --program) PROG="$2"; shift ;;
        *) echo "usage: sudo $0 [--pause] [--program NAME]" >&2; exit 2 ;;
    esac
    shift
done
BIN="$ROOT/build/bench/$PROG"
OUT="$ROOT/demo/out"

if [ "$(id -u)" -ne 0 ]; then
    echo "pctsched loads a BPF scheduler, which needs root: sudo $0 $*" >&2
    exit 1
fi
[ -x "$BIN" ] || { echo "no such program: $BIN (build first)" >&2; exit 1; }

bold=$(tput bold 2>/dev/null || true); dim=$(tput dim 2>/dev/null || true); off=$(tput sgr0 2>/dev/null || true)
act() {
    echo
    echo "${bold}=== $1${off}"
    [ -n "${2:-}" ] && echo "${dim}$2${off}"
    echo
}
pause() { [ "$PAUSE" = 1 ] && { read -r -p "${dim}[Enter]${off}" _ </dev/tty || true; }; }
now() { date +%s.%N; }
since() { awk -v a="$1" -v b="$(now)" 'BEGIN { printf "%.1f", b - a }'; }

rm -rf "$OUT"
mkdir -p "$OUT"
finish() { [ -n "${SUDO_USER:-}" ] && chown -R "$SUDO_USER:" "$ROOT/demo" 2>/dev/null; }
trap finish EXIT

echo "${bold}pctsched demo${off}: $PROG"
echo
sed -n '/^static void \*worker/,/^}/p;/^int main/,/^}/p' "$ROOT/bench/own_bugs/$PROG.c" 2>/dev/null \
    | sed 's/^/    /'
pause

act "1. Linux's default scheduler, 1000 runs" \
    "Each run starts the program normally; any crash or hang counts as finding the bug."
t=$(now)
python3 "$ROOT/eval/baseline.py" --runs 1000 --out "$OUT/baseline.json" "$PROG"
echo
echo "${bold}-> $(python3 -c "import json;r=json.load(open('$OUT/baseline.json'))['results']['$PROG'];print(f\"{r['runs']-r['ok']} failures in {r['runs']} runs\")") ($(since "$t") s)${off}"
pause

act "2. pctsched: PCT on one CPU, stop at the first failure" \
    "Random thread priorities plus d-1 priority change points per run (PCT, depth 3)."
t=$(now)
"$PCT" --seed 2026 --runs 1000 --stop-on-failure --timeout 1 --trace-dir "$OUT/traces" -- "$BIN" \
    2>&1 | grep -vE '^\[pctsched\] (detached|attached|invariants|trace completeness|totals|per run)|^  \(reruns|^   from hardware|^   the same way\)'
TR=$(ls "$OUT"/traces/*.pcttrace 2>/dev/null | head -1)
echo
if [ -z "$TR" ]; then
    echo "${bold}-> no failure found; rerun the demo (different luck) or pick another program${off}"
    exit 1
fi
echo "${bold}-> found it in run $(basename "$TR" | sed -E 's/run-0*([0-9]+).*/\1/') ($(since "$t") s, including loading the scheduler)${off}"
pause

act "3. What happened: the failing run's schedule" \
    "Every scheduling decision of that run was recorded through a BPF ring buffer."
"$TRACE_TOOL" info "$TR"
echo
"$TRACE_TOOL" schedule "$TR"
"$TRACE_TOOL" perfetto "$TR" "$OUT/$PROG.perfetto.json"
echo "${dim}(drag $OUT/$PROG.perfetto.json onto https://ui.perfetto.dev: the file is opened in the browser, not uploaded)${off}"
pause

act "4. Replay the failing run from its trace, 10 times" \
    "Same seed, same priorities and change points: the failure should come back."
"$PCT" --replay "$TR" --runs 10 --save none 2>&1 | grep -E '^\[run [0-9]+\]|replay: '
pause

act "5. Replay under ptrace until it crashes again, stop it there, open it in GDB" \
    "ptrace shifts timing a little, so this may take a few replays."
"$PCT" --replay "$TR" --runs 20 --stop-on-failure --save none --core-dir "$OUT/core" 2>&1 | grep -E 'core: |SIGSEGV in thread|^      [a-z_]+\+0x|replay: '
CORE=$(ls "$OUT"/core/core-* 2>/dev/null | head -1)
if [ -n "$CORE" ]; then
    echo
    gdb -q -batch -ex 'set debuginfod enabled off' -ex 'info threads' -ex 'thread apply all bt 6' \
        -ex 'print cfg' "$BIN" "$CORE" 2>&1 \
        | grep -vE '^\[New LWP|^warning: Can.t open file|^warning: [0-9]+\s|^Downloading|^\[Thread debugging|^Using host libthread_db'
    if [ "$PROG" = order_violation ]; then
        echo
        echo "${bold}-> the worker (thread 2) faulted at line 13 reading cfg->verbose with cfg == NULL"
        echo "   (fault address 0x0); main (thread 1) has since stored cfg and is waiting in"
        echo "   pthread_join, which is why 'print cfg' now shows a pointer: the store came too late.${off}"
    fi
    echo
    echo "${dim}interactive: gdb $BIN $CORE${off}"
else
    echo "no core captured"
fi
echo
echo "${bold}done.${off} outputs in $OUT"
