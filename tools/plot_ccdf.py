#!/usr/bin/env python3
"""Plot latency distributions from the CCDF lines that both engine builds print.

    plot_ccdf.py run1.log run2.log ... -o ccdf.svg [--metric latency] [--mhz 1500] [--title ...]

One line per label. If a label appears in several files they are repeated runs: the line
is their median and the band is their spread, because a difference smaller than the
spread is not a result. Writes SVG with no dependencies.
"""
import argparse, collections, math, statistics

PALETTE = ["#2a6fdb", "#d1495b", "#2e8b57", "#8a5cc2", "#c77d0a", "#4f5258"]


def load(paths, metric):
    runs = collections.defaultdict(lambda: collections.defaultdict(list))     # label -> ppm -> cycles
    for p in paths:
        for line in open(p, errors="replace"):
            f = line.split()
            if len(f) == 5 and f[0] == "CCDF" and f[2] == metric:
                runs[f[1]][int(f[3])].append(int(f[4]))
    return runs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+")
    ap.add_argument("-o", "--out", default="ccdf.svg")
    ap.add_argument("--metric", default="latency", choices=["latency", "service"])
    ap.add_argument("--mhz", type=float, help="convert cycles to nanoseconds")
    ap.add_argument("--title", default="Share of orders slower than a given latency")
    a = ap.parse_args()
    runs = load(a.logs, a.metric)
    if not runs:
        raise SystemExit("no CCDF lines for that metric in those files")
    scale, unit = (1000 / a.mhz, "ns") if a.mhz else (1, "cycles")
    W, H, L, R, T, B = 960, 500, 112, 200, 56, 58
    xs = [v * scale for r in runs.values() for vs in r.values() for v in vs if v]
    x0, x1 = math.floor(math.log10(min(xs))), math.ceil(math.log10(max(xs)))
    y0 = math.floor(math.log10(min(ppm for r in runs.values() for ppm in r) / 1e6))
    X = lambda v: L + (W - L - R) * (math.log10(max(v, 10 ** x0)) - x0) / max(1, x1 - x0)
    Y = lambda ppm: T + (H - T - B) * math.log10(ppm / 1e6) / y0
    s = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" font-family="system-ui,sans-serif" font-size="13">',
         f'<rect width="{W}" height="{H}" fill="#fff"/><text x="{L}" y="28" font-size="17" font-weight="600" fill="#111">{a.title}</text>']
    for e in range(x0, x1 + 1):
        s.append(f'<path d="M{X(10 ** e):.1f} {T}V{H - B}" stroke="#e3e4e7"/>'
                 f'<text x="{X(10 ** e):.1f}" y="{H - B + 18}" text-anchor="middle" fill="#4f5258">{10 ** e:,}</text>')
    for e in range(0, y0 - 1, -1):
        y, name = Y(10 ** e * 1e6), "all" if e == 0 else f"1 in {10 ** -e:,}"
        s.append(f'<path d="M{L} {y:.1f}H{W - R}" stroke="#e3e4e7"/><text x="{L - 8}" y="{y + 4:.1f}" text-anchor="end" fill="#4f5258">{name}</text>')
    s.append(f'<text x="{(L + W - R) / 2}" y="{H - 14}" text-anchor="middle" fill="#4f5258">{a.metric}, {unit} (log scale)</text>')
    ends = []
    for i, (label, pts) in enumerate(sorted(runs.items())):
        c, pts = PALETTE[i % len(PALETTE)], sorted(pts.items(), reverse=True)
        if any(len(v) > 1 for _, v in pts):
            lo = " ".join(f"{X(min(v) * scale):.1f},{Y(p):.1f}" for p, v in pts)
            hi = " ".join(f"{X(max(v) * scale):.1f},{Y(p):.1f}" for p, v in reversed(pts))
            s.append(f'<polygon points="{lo} {hi}" fill="{c}" opacity=".15"/>')
        line = [(X(statistics.median(v) * scale), Y(p)) for p, v in pts]
        s.append(f'<polyline points="{" ".join(f"{x:.1f},{y:.1f}" for x, y in line)}" fill="none" stroke="{c}" stroke-width="2.2"/>')
        ends.append([line[-1][1], line[-1][0], label, c])
    ends.sort(key=lambda e: e[1])                       # a key beside the plot, best tail first
    for i, (_, _, label, c) in enumerate(ends):
        y = T + 14 + 22 * i
        s.append(f'<path d="M{W - R + 16} {y - 4}h18" stroke="{c}" stroke-width="3"/>'
                 f'<text x="{W - R + 40}" y="{y}" fill="#111">{label}</text>')
    with open(a.out, "w") as f:
        f.write("\n".join(s + ["</svg>\n"]))
    print(a.out)


main()
