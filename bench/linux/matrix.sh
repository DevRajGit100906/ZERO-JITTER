#!/bin/sh
# Phase 10, Linux's half: the same engine, one change at a time. Run as root on the board.
#
#   matrix.sh OUTDIR [RUNS]
#
# Two of the steps are kernel parameters, so they need a reboot. The script runs whatever
# the current boot allows and labels it; run it once per boot:
#
#   boot 1   default command line                                    linux-default, linux-pinned
#   boot 2   isolcpus=1-3 nohz_full=1-3 rcu_nocbs=1-3                linux-isolated
#   boot 3   ... plus irqaffinity=0                                  linux-irq, linux-huge
#
# If it stops with an illegal instruction, user-mode rdcycle is blocked: either
#   sysctl kernel.perf_user_access=2
# or rebuild with  make -C bench/linux USE_TIME=1  (and say so beside the numbers).
set -e
OUT=${1:?usage: matrix.sh OUTDIR [RUNS]}
RUNS=${2:-3}
B=${B:-build/linux}
ARGS="n=1000000 rate=100000"
mkdir -p "$OUT"

{   # a number without these means nothing
    date; uname -a; cat /proc/cmdline; sed -n '1,40p' /proc/cpuinfo
    cat /sys/devices/system/cpu/cpu1/cpufreq/scaling_governor /sys/devices/system/cpu/cpu1/cpufreq/scaling_cur_freq 2>/dev/null || true
    git rev-parse HEAD 2>/dev/null || true
    strings "$B/engine" | grep -m1 'GCC:\|clang version' || true
    echo "engine $ARGS"
} > "$OUT/environment.$(date +%s).txt"

run() { label=$1; shift; for r in $(seq "$RUNS"); do "$B/engine" $ARGS label="$label" "$@" > "$OUT/$label.$r.log"; done; echo "done $label"; }

if grep -q 'irqaffinity=' /proc/cmdline; then
    run linux-irq producer=0 cpu=1
    echo 256 > /proc/sys/vm/nr_hugepages
    run linux-huge producer=0 cpu=1 huge=1 mlock=1
elif grep -q 'nohz_full=' /proc/cmdline; then
    run linux-isolated producer=0 cpu=1
else
    run linux-default
    run linux-pinned producer=0 cpu=1
fi
echo "now: python3 tools/matrix.py table $OUT/*.log"
