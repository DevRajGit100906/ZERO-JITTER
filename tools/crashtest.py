#!/usr/bin/env python3
"""make crashtest: cut the power at a random moment, over and over, and check what survived.

Each run boots with a fresh log, has user/crashload.c append records as fast as it can,
kills the machine, and then checks three things:

  prefix      the log holds records 1..k exactly as sent, with nothing missing, altered
              or invented
  durable     k is at least the last record the kernel acknowledged before it died
  agreement   the kernel's own recovery, on the next boot, finds the same k as the
              independent reader in tools/zj.py

Two ways to die. "kill" is SIGKILL to QEMU at a random time: real interruption, but the
host keeps completed writes, so it cannot reorder them. "inject" uses the kernel's fault
layer (fault=N), where every write since the last flush is kept, lost or torn at random:
that is what a disk with a volatile cache can do, and what the flushes are there for.

--broken runs with the flushes removed and expects the tester to notice. A test that
cannot fail proves nothing.
"""
import argparse, concurrent.futures, os, random, re, struct, subprocess, sys, tempfile, time
import mkdisk, zj

M = (1 << 64) - 1


def mix(x):
    x ^= x >> 30; x = x * 0xBF58476D1CE4E5B9 & M
    x ^= x >> 27; x = x * 0x94D049BB133111EB & M
    return x ^ x >> 31


def record(seed, n):                        # user/crashload.c's make()
    words = 2 + mix((seed ^ n * 0x9E3779B97F4A7C15 & M) & M) % 60
    return struct.pack(f"<{words}Q", n, *(mix((seed + n * 1000 + i) & M) for i in range(1, words)))


def last_ack(text):
    acks = re.findall(r"^ACK (\d+)$", text, re.M)       # whole lines only: the last may be cut short
    return int(acks[-1]) if acks else 0


def one(run, a):
    rng = random.Random(a.seed * 1000003 + run)
    seed, batch = rng.randrange(1, 1 << 30), rng.choice([1, 2, 8, 32, 128])
    how = a.mode if a.mode != "both" else ("kill", "inject")[run % 2]
    broken = "olog=noflush " if a.broken else ""
    with tempfile.TemporaryDirectory(dir=a.tmp) as d:
        img = f"{d}/disk.img"
        mkdisk.build(img, [], fs_mb=2, log_mb=16)
        args = f"{broken}run=crashload:send:{seed}:{batch}"
        if how == "inject":
            args += f" fault={rng.randrange(3, 400)} faultseed={rng.randrange(1, 1 << 30)}"
            out, late = zj.boot(f"{a.build}/kernel.elf", args, img, cpus=2, mem="64M", timeout=60)
            if late or "power cut" not in out:
                return run, how, 0, 0, "the fault never fired:\n" + out[-800:]
        else:
            with open(f"{d}/out", "wb") as f:
                p = subprocess.Popen(zj.qemu_cmd(f"{a.build}/kernel.elf", args, img, 2, "64M"), stdin=subprocess.DEVNULL, stdout=f, stderr=f)
                deadline = time.time() + 60             # let it boot, then strike
                while b"CHECK OK" not in open(f"{d}/out", "rb").read() and time.time() < deadline and p.poll() is None:
                    time.sleep(0.01)
                time.sleep(rng.random() * 0.5)
                p.kill()
                p.wait()
            out = zj.clean(open(f"{d}/out", "rb").read())
            if "CHECK OK" not in out:
                return run, how, 0, 0, "never started:\n" + out[-800:]
        acked = last_ack(out)
        kept = 0
        try:
            for _, _, payload in zj.read_log(img):
                kept += 1
                if payload != record(seed, kept):
                    return run, how, acked, kept, f"record {kept} is not what was sent"
        except ValueError as e:
            return run, how, acked, kept, str(e)
        if kept < acked:
            return run, how, acked, kept, f"acknowledged {acked} records but only {kept} survived"
        again, late = zj.boot(f"{a.build}/kernel.elf", f"run=crashload:check:{seed}", img, cpus=2, mem="64M", timeout=60)
        m = re.search(r"^CHECK OK (\d+)$", again, re.M)
        if late or not m or int(m[1]) != kept:
            return run, how, acked, kept, "the kernel's recovery disagrees:\n" + again[-800:]
        return run, how, acked, kept, None


ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--build", default="build")
ap.add_argument("--runs", type=int, default=100)
ap.add_argument("--mode", choices=["kill", "inject", "both"], default="both")
ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--tmp", help="where to put the disk images")
ap.add_argument("--broken", action="store_true", help="remove the flushes; succeed only if that is caught")
a = ap.parse_args()

start, failed, total, beyond, mid = time.time(), 0, {"kill": 0, "inject": 0}, 0, 0
with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
    for job in concurrent.futures.as_completed([pool.submit(one, r, a) for r in range(a.runs)]):
        run, how, acked, kept, problem = job.result()
        total[how] += 1
        beyond += kept > acked              # committed, but died before saying so: allowed
        mid += acked > 0
        if problem:
            failed += 1
            if failed <= 5:
                print(f"run {run} ({how}): {problem}", flush=True)
        if sum(total.values()) % 100 == 0:
            print(f"... {sum(total.values())} runs, {failed} failures, {time.time() - start:.0f} s", flush=True)

print(f"{a.runs} crashes ({total['kill']} kills, {total['inject']} injected), {mid} after at least one commit, "
      f"{beyond} with a commit that was never acknowledged, {failed} failures, {time.time() - start:.0f} s")
if a.broken:
    print("CRASHTEST", "PASS: the missing flushes were caught" if failed else "FAIL: broken flushes went unnoticed")
    sys.exit(not failed)
print("CRASHTEST", "FAIL" if failed else "PASS")
sys.exit(failed != 0)
