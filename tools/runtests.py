#!/usr/bin/env python3
"""make test: boot the kernel once per configuration and check what it says.

Each case is a boot, so one cannot spoil the next. Exit status 1 if anything fails.
"""
import argparse, concurrent.futures, filecmp, os, re, shutil, subprocess, sys, tempfile, time
import zj

ap = argparse.ArgumentParser()
ap.add_argument("--build", default="build")
ap.add_argument("--only", help="run the cases whose name contains this")
ap.add_argument("--jobs", type=int, default=max(1, min(4, (os.cpu_count() or 4) // 4)))
ap.add_argument("-v", "--verbose", action="store_true")
ap.add_argument("--release", action="store_true", help="a DEBUG=0 build: the lock-order checker is not in it")
a = ap.parse_args()
KERNEL, DISK = f"{a.build}/kernel.elf", f"{a.build}/fresh.img"
results = []


def case(name, args, want, never=("PANIC", "FAIL", "kernel trap"), disk=True, timeout=240, **kw):
    """One boot: every regex in want must match, none in never may."""
    with tempfile.TemporaryDirectory() as d:
        img = None
        if disk:
            img = f"{d}/disk.img"
            shutil.copyfile(DISK, img)
        start = time.time()
        out, late = zj.boot(KERNEL, args, img, timeout=timeout, **kw)
        bad = [f"timed out after {timeout} s"] if late else []
        bad += [f"missing: {w}" for w in want if not re.search(w, out, re.M)]
        bad += [f"found: {n}" for n in never if re.search(n, out)]
        return name, bad, out, time.time() - start


def engine_case(name):
    """The same stream through both builds, compared byte for byte; then a rebuild from the log."""
    n, start = 200000, time.time()
    with tempfile.TemporaryDirectory() as d:
        img, ours, theirs = f"{d}/disk.img", f"{d}/zj.bin", f"{d}/linux.bin"
        shutil.copyfile(DISK, img)
        out, late = zj.boot(KERNEL, f"isolate=1-3 run=engine:n={n}:log=1", img, mem="512M", timeout=240)
        bad = ["timed out"] if late else []
        if not re.search(r"^EXIT engine 0", out, re.M) or "PANIC" in out:
            bad.append("engine failed")
        if not re.search(r"^TRAPS .* traps=0 .* allocs=0 ", out, re.M):
            bad.append("the engine's hart took traps, or it allocated")
        subprocess.run([f"{a.build}/linux/engine", f"n={n}", f"events={theirs}"], check=True, stdout=subprocess.DEVNULL)
        subprocess.run([sys.executable, "tools/olog.py", img, "--events", ours], check=True, stdout=subprocess.DEVNULL)
        if os.path.getsize(theirs) == 0 or not filecmp.cmp(ours, theirs, shallow=False):
            bad.append("event logs differ between Linux and Zero-Jitter")
        again, late = zj.boot(KERNEL, "run=engine:rebuild", img, mem="512M", timeout=240)
        if late or not re.search(rf"^REBUILD OK orders={n} .*clean_shutdown=1", again, re.M):
            bad.append("the book could not be rebuilt from the log")
        # Again, but the power fails part way: the end is lost and the rest must still be exact.
        shutil.copyfile(DISK, img)
        cut, _ = zj.boot(KERNEL, f"isolate=1-3 run=engine:n={n}:log=1 fault=60 faultseed=9", img, mem="512M", timeout=240)
        after, late = zj.boot(KERNEL, "run=engine:rebuild", img, mem="512M", timeout=240)
        m = re.search(r"^REBUILD OK orders=(\d+) .*clean_shutdown=0", after, re.M)
        if "power cut" not in cut or late or not m or not 0 < int(m[1]) < n:
            bad.append("the book could not be rebuilt after a crash")
        again += cut + after
        return name, bad, out + again, time.time() - start


def policy_case(name):
    """One workload under three schedulers, checked against what OSTEP says about each."""
    start, got, out, bad = time.time(), {}, "", []
    for policy in ("rr", "mlfq", "stride"):
        text, late = zj.boot(KERNEL, f"run=workload sched={policy}", None, timeout=120)
        out += text
        for m in re.finditer(r"^WORKLOAD (\S+) (\S+) turnaround_us=(\d+) response_us=(\d+)", text, re.M):
            got[m[1], m[2]] = int(m[3]), int(m[4])
    if len(got) != 12:
        return name, ["a run failed"], out, time.time() - start
    if got["mlfq", "interactive"][1] * 4 > got["rr", "interactive"][1]:
        bad.append("MLFQ should answer short jobs much sooner than round robin")
    if got["mlfq", "i/o-like"][0] > got["rr", "i/o-like"][0]:
        bad.append("MLFQ should finish I/O-like jobs sooner than round robin")
    if got["mlfq", "gamer"][0] < 0.8 * got["mlfq", "cpu-bound"][0]:
        bad.append("yielding just before the slice ends should not beat MLFQ (rule 4)")
    return name, bad, out, time.time() - start


def host_case(name):
    start = time.time()
    r = subprocess.run([f"{a.build}/linux/test_engine"], capture_output=True, text=True)
    return name, [] if r.returncode == 0 else ["failed"], r.stdout, time.time() - start


SELF = [r"^SELFTEST PASS"]
USER = [r"^USERTESTS PASS", r"^EXIT usertests 0"]
CASES = [
    ("banner from the device tree", case, ("run=echo:hi", [r"4 harts, 256 MiB RAM at 80000000, timebase 10000000 Hz", r"^hi$", r"^EXIT echo 0"]), {}),
    ("in-kernel tests, 4 harts", case, ("selftest", SELF), {}),
    ("in-kernel tests, 1 hart", case, ("selftest", SELF), {"cpus": 1}),
    ("in-kernel tests, 8 harts, mlfq", case, ("selftest sched=mlfq", SELF), {"cpus": 8}),
    ("in-kernel tests, isolated, SBI timer", case, ("selftest isolate=1-3 timer=sbi", SELF), {}),
    ("in-kernel tests, a core like the U74", case, ("selftest", SELF), {"cpu": "rv64,sstc=off,svadu=off"}),
    ("user tests, a core like the U74", case, ("run=usertests", USER), {"cpu": "rv64,sstc=off,svadu=off"}),
    ("in-kernel tests, 4 GiB, gigapage mappings", case, ("selftest", SELF), {"mem": "4G"}),
    ("user tests, round robin", case, ("run=usertests", USER), {}),
    ("user tests, mlfq, write-back cache", case, ("run=usertests sched=mlfq bcache=wb", USER), {}),
    ("user tests, stride, 1 hart", case, ("run=usertests sched=stride", USER), {"cpus": 1}),
    ("user tests, isolated, periodic tick", case, ("run=usertests isolate=1-3 tick=periodic", USER), {}),
    ("user tests, no disk", case, ("run=usertests", USER), {"disk": False}),
    ("shell: typed input", case,
     ("", [r"hello shell[\s\S]*hello shell", r"Welcome to Zero-Jitter", r"sh: nosuch: not found", r"-\s+\d+ sh$", r"powering off"]),
     {"stdin": b"echo hello shell\ncat /etc/motd\nnosuch\nls /bin\npoweroff\n"}),
    ("tick count every second, histogram on Ctrl-T", case,
     ("heartbeat tick=periodic", [r"jiffies \d+, ticks taken: cpu0 [1-9]", r"timer handler duration", r"^cpu 1: \d+ traps"]),
     {"stdin": b"noise 2 1\nps\n\x14\npoweroff\n"}),
    ("schedulers behave as OSTEP predicts", policy_case, (), {}),
    ("context switch cost is measured", case, ("run=switchbench", [r"^SWITCH .* p50 \d+"]), {}),
    ("stride shares CPU 1:2:3", case, ("run=stride:5 sched=stride", [r"^STRIDE PASS"]), {}),
    ("locks keep count, 4 harts", case, ("run=lockbench", [r"^LOCKBENCH PASS"]), {}),
    ("litmus: fences forbid weak outcomes", case, ("run=litmus:300000", [r"^LITMUS PASS"]), {}),
    ("page faults and dTLB misses are counted", case,
     ("run=faultbench", [r"^4 KiB, demand\s+8192 ", r"^4 KiB, pre-faulted\s+0 ", r"^2 MiB, demand\s+16 ", r"^EXIT faultbench 0"]), {}),
    ("crash log recovers after a torn batch", case, ("run=crashload:send:7:8 fault=40 faultseed=3", [r"^ACK \d+", r"power cut at request 40"]), {}),
    ("isolation under pressure", case, ("isolate=1-3 run=isotest", [r"^ISOTEST PASS"]), {}),
    ("isolated hart: zero traps in 10 s", case,
     ("isolate=1-3 run=noise:10:1", [r"^NOISE tick=2 isolated=1 traps=0 ", r"traps on cpu 0 meanwhile: [1-9]"]), {}),
    ("the baseline does tick", case, ("isolate=1-3 tick=periodic run=noise:3:1", [r"^NOISE tick=0 isolated=1 traps=[1-9]\d{3}"]), {}),
    ("tickless idle quiets hart 0 only", case,
     ("isolate=1-3 tick=idle run=noise:3:1", [r"^NOISE tick=1 isolated=1 traps=[1-9]\d{3}", r"traps on cpu 0 meanwhile: \d{1,3} "]), {}),
    ("stack overflow hits the guard page", case, ("crash=stack", [r"kernel stack overflow", r"^PANIC"]), {"never": ("survived",)}),
    ("null write panics with a backtrace", case, ("crash=null", [r"^PANIC", r"^backtrace"]), {"never": ("survived",)}),
    ("text is not writable", case, ("crash=wx", [r"^PANIC"]), {"never": ("survived",)}),
    ("lock-order inversion is caught", case, ("crash=lockorder", [r"PANIC.*lock order"]), {"never": ("survived",)}),
    ("engine tests and differential run", host_case, (), {}),
    ("engine: identical log, zero traps, rebuild, crash", engine_case, (), {}),
]

todo = [c for c in CASES if (not a.only or a.only in c[0]) and not (a.release and "lock-order inversion" in c[0])]
with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
    for job in [pool.submit(fn, name, *args, **kw) for name, fn, args, kw in todo]:
        name, bad, out, secs = job.result()
        results.append(not bad)
        print(f"{'FAIL' if bad else 'PASS'}  {name}  ({secs:.0f} s)", flush=True)
        for b in bad:
            print(f"        {b}")
        if bad or a.verbose:
            print("\n".join("        | " + line for line in out.splitlines()[-60:]))
print(f"\n{sum(results)} of {len(results)} passed")
sys.exit(not all(results))
