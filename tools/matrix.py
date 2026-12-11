#!/usr/bin/env python3
"""Phase 10: run Zero-Jitter's configurations, changing one thing at a time, and
summarise any set of logs - these, the board's, or bench/linux/matrix.sh's.

    matrix.py run [--runs 3] [--out build/matrix]     boot each configuration under QEMU
    matrix.py args                                    print the boot arguments, for a board
    matrix.py table LOG...                            percentiles, with the spread between runs

Under QEMU only the trap counts mean anything. The latencies it prints there describe the
host's scheduler; run the same arguments on a board to learn about this kernel.
"""
import argparse, collections, os, re, statistics
import mkdisk, zj

# label: (kernel arguments, engine arguments). Each row differs from the one above in one way,
# in the same order as bench/linux/matrix.sh, so the two tables line up.
BASE = "n=1000000:rate=100000:log=1"
CONFIGS = collections.OrderedDict([
    ("zj-tick-allirq-4k", ("isolate=1-3 tick=periodic irqaff=all", "pages=4k:pin=0")),
    ("zj-tick-allirq-4k-pin", ("isolate=1-3 tick=periodic irqaff=all", "pages=4k")),
    ("zj-tick-4k", ("isolate=1-3 tick=periodic", "pages=4k")),
    ("zj-full-4k", ("isolate=1-3 tick=full", "pages=4k")),
    ("zj-full-2m", ("isolate=1-3 tick=full", "pages=2m")),
])


def args_for(label):
    kernel, engine = CONFIGS[label]
    return f"{kernel} run=engine:{BASE}:{engine}:label={label}"


def table(paths):
    lat, traps, why = (collections.defaultdict(list) for _ in range(3))
    for p in paths:
        for line in open(p, errors="replace"):
            if m := re.match(r"LATENCY (\S+) latency n=(\d+) p50=(\d+) p99=(\d+) p99\.9=(\d+) p99\.99=(\d+) max=(\d+)", line):
                lat[m[1]].append([int(x) for x in m.groups()[1:]])
            elif m := re.match(r"TRAPS label=(\S+) .*?traps=(\d+)", line):
                traps[m[1]].append(int(m[2]))
            elif m := re.match(r"ATTRIB (\S+) (\S+) (\d+)", line):
                why[m[1]].append((m[2], int(m[3])))
    cell = lambda v: f"{int(statistics.median(v)):,}" + (f" ({min(v):,}-{max(v):,})" if len(v) > 1 else "")
    print("Cycles: median of runs (lowest-highest)\n")
    print("| configuration | runs | samples | p50 | p99 | p99.9 | p99.99 | max | traps |")
    print("|---|---|---|---|---|---|---|---|---|")
    for label, rows in lat.items():
        cols = list(zip(*rows))
        print(f"| {label} | {len(rows)} | {cols[0][0]:,} | " + " | ".join(cell(c) for c in cols[1:]) +
              f" | {cell(traps[label]) if traps[label] else 'n/a'} |")
    if why:
        print("\n| configuration | cause of samples above p99.9 |\n|---|---|")
        for label, items in why.items():
            total = collections.Counter()
            for cause, n in items:
                total[cause] += n
            s = sum(total.values())
            print(f"| {label} | " + ", ".join(f"{c} {100 * n / s:.1f}%" for c, n in total.most_common()) + " |")


ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("what", choices=["run", "args", "table"])
ap.add_argument("logs", nargs="*")
ap.add_argument("--build", default="build")
ap.add_argument("--out", default="build/matrix")
ap.add_argument("--runs", type=int, default=3)
a = ap.parse_args()
if a.what == "args":
    for name in CONFIGS:
        print(args_for(name))
elif a.what == "table":
    table(a.logs)
else:
    os.makedirs(a.out, exist_ok=True)
    made = []
    for r in range(a.runs):                         # interleaved, so slow drift hits every configuration alike
        for name in CONFIGS:
            mkdisk.build(f"{a.out}/disk.img", [], fs_mb=2, log_mb=256)
            out, late = zj.boot(f"{a.build}/kernel.elf", args_for(name), f"{a.out}/disk.img", mem="512M", timeout=300)
            if late or "EXIT engine 0" not in out:
                raise SystemExit(f"{name} failed:\n{out[-2000:]}")
            made.append(f"{a.out}/{name}.{r}.log")
            with open(made[-1], "w") as f:
                f.write(f"# {args_for(name)}\n{out}")
            print("done", made[-1], flush=True)
    os.remove(f"{a.out}/disk.img")
    table(made)
