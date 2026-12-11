# Zero-Jitter: project report

## Summary

The project asks how much of a matching engine's tail latency belongs to the operating system,
and tries to answer it by building a kernel that can be told to leave one CPU alone.

The kernel is new, written for RISC-V RV64 and run on QEMU's `virt` machine. It boots on up to
eight harts, with Sv39 paging, processes, copy-on-write `fork`, three interchangeable schedulers,
spin and sleep locks with a lock-order checker, a virtio-blk driver, a buffer cache, a small file
system, and a crash-consistent append-only log. On top of that it can dedicate a hart to a single
thread and then stop interrupting it: no timer tick, no device interrupts, no page faults, no TLB
shootdowns. The thread it was built for is a freestanding C++20 matching engine, which also
compiles for Linux so the two runs can be compared.

**The isolation works and is measured; the latency claim is not made.** On an isolated hart the
engine ran ten million orders and 60-second polling loops without taking a single trap, against
roughly a thousand a second with a conventional tick. But a latency measured under QEMU describes
the host laptop's scheduler, not this kernel, so the question the project set out to answer is
still open. It needs a physical board. What is finished is the mechanism and the apparatus that
will measure it: 93 of the plan's 115 steps are done and tested, 3 more are written, and the
remaining 19 are the hardware and measurement phases.

## 1. The question

A matching engine's throughput is easy; its worst case is not. A 99.99th-percentile order that
takes a thousand times the median usually did nothing unusual — it was interrupted. The suspects
are all in the operating system: the scheduling-clock interrupt, device interrupts delivered to
whichever core is handy, a page fault on first touch, a TLB shootdown from another thread's
`munmap`, a kernel thread waking up on the wrong core.

Linux has knobs for most of this (`isolcpus`, `nohz_full`, `rcu_nocbs`, IRQ affinity, `mlockall`,
huge pages). The point of writing a kernel instead of turning the knobs is that each guarantee
becomes a refusal at a single identifiable place in the code, and the kernel can count what it
could not prevent.

## 2. What was built

90 files in the repository: 68 of C11, C++20 and RISC-V assembly, 8,134 lines between them, 9 of
Python and shell for the test and measurement harness, 735 lines, and then the build files and
these documents.

| Area | Lines | Contents |
|---|---|---|
| `kernel/` | 5,507 | Boot, traps, Sv39 paging, buddy and slab allocators, processes and threads, 34 system calls, locks, three schedulers, isolation, virtio-blk, buffer cache, file system, order log, PMU access, in-kernel self-tests |
| `user/` | 1,539 | A small C library, a shell, nine programs for the experiments, two test programs, the engine's driver |
| `engine/` | 576 | The order book, the SPSC rings, the deterministic stream and the measured loop. No OS in it |
| `bench/linux/` | 390 | The same engine built for Linux, its tests, and the Linux half of the comparison |
| `tools/` | 692 | Disk images, boot helper, test runner, crash tester, the configuration sweep, the CCDF plot |

Three parts carry the project; the rest is the operating system they need.

**Isolation** (`kernel/isolate.c`, and one line in each decision it touches). `isolate=1-3` makes
cpu 0 the housekeeper. Thread placement excludes isolated harts unless a thread asks for one by
name; work stealing skips them as thief and as victim; the PLIC enables every device source in
cpu 0's context only; timers live on one list serviced by cpu 0; deferred work, including freeing
an address space, is queued to a thread on cpu 0; `pin()` populates and locks an address space,
after which it refuses the operations that would need a shootdown.

**Stopping the tick** (`kernel/timer.c`). An isolated hart running one thread with an empty run
queue stops its timer entirely. The race that matters is a thread arriving just as the hart
decides to stop, and it is settled by having both sides decide under the run-queue lock: the hart
reads its queue length and then sets `tick_on`, while a waker enqueues and then reads `tick_on`.
Whichever acts second sees the other, so either the hart keeps ticking or the waker sends an IPI.
With no tick, CPU time is accumulated at every kernel entry and exit instead of sampled.

**The order log** (`kernel/olog.c`). Everything that must survive a power cut goes into an
append-only log on its own partition, not the file system. A commit writes its records, flushes,
writes a commit marker in a sector of its own, flushes again, and only then tells the caller the
orders are safe. Recovery replays from the last checkpoint and stops at the first record that
fails its CRC32C. Each mount begins a new epoch, so good-looking records left behind by an
abandoned batch — with exactly the sequence numbers about to be reused — can never be mistaken
for new ones.

[DESIGN.md](DESIGN.md) has the memory map, the trap path, the `sfence.vma` rule, the lock order,
the scheduler interface and the log format.

## 3. How it was checked

Automated: `make test` boots the kernel 32 times with different hart counts, schedulers, cache
modes, memory sizes and CPU models, and checks the output of each. It includes an in-kernel
self-test of 13 groups, a user-mode test program of 16 groups, four cases that require a panic,
and a case that puts 200,000 orders through both builds of the engine, compares the event logs
byte for byte, rebuilds the book from the log, and then does it again with the power cut part way
through. The suite passed 32 of 32 eight times in a row from a clean copy of the tree, and also
passes in a release build, where the lock-order checker is compiled out and its case is skipped
by design.

Beyond the suite: 1,000 simulated power cuts, the configuration sweep of §4 three times over, a
60-second isolation run, and the same engine comparison at ten million orders
(`tools/bigrun.sh`), which is the plan's own acceptance test for Phase 8.

Everything below ran under QEMU 8.2.2 in WSL2 on an Intel Core Ultra 7 255H, with GCC 13.2.0 for
the kernel and clang 18.1.3 for the engine.

### Isolation

A pinned polling loop on cpu 1, with cpu 0 reading its trap counters.

| `isolate=1-3`, 1,000 Hz | Traps on cpu 1 | Traps on cpu 0 |
|---|---|---|
| `tick=periodic` — a conventional kernel, 3 s | 2,979 | 3,091 |
| `tick=idle` — tickless when idle, 3 s | 2,970 | 122 |
| `tick=full`, 3 s | **0** | 122 |
| `tick=full`, 60 s | **0** | 2,382 |

Isolation under load is tested rather than asserted: twelve busy processes never landed on an
isolated hart, a second thread woken every 5 ms beside a spinner was serviced all 40 times and
the tick stopped again afterwards, and no device interrupt was ever delivered off hart 0.

### The engine

Ten million orders on an isolated hart, seed 1:

| | |
|---|---|
| Events produced | 13,394,322, CRC32C `00d3c55e`, book digest `b52e833f866f2209` |
| Traps on the engine's hart | 0 |
| Allocations after start-up | 0 |
| Event log against the Linux build | 642,927,456 bytes, identical under `cmp` |
| Book rebuilt from the order log | same digest, every event reproduced |

The book itself is checked separately, on the host, against a reference written with `std::map`
and `std::list`: a million random commands, every event equal. That is what makes the identical
logs worth having — they agree because both builds are right, not merely because both run the
same code.

### Crash consistency

| Test | Result |
|---|---|
| 1,000 power cuts, half by killing QEMU, half by injected write faults | 0 failures: every recovery was an exact prefix and nothing acknowledged was lost |
| The same tester with the log's flushes removed | 40 of 40 caught |
| Rebuilding the book after a cut part way through a run | the right book for the orders that survived |

The second row is the one that makes the first mean anything: a crash test that cannot fail is
not a test. Recovery is checked against an independent reader written in Python, not against the
kernel's own parser.

### The rest

Verified against what the textbook says should happen, in the self-test and the suite: MLFQ
answers short jobs immediately and cannot be cheated by yielding just before a slice ends (all
three policies bill elapsed time from the `time` CSR, not whole ticks); stride with 1:2:3 tickets
gave 16.82% / 33.30% / 49.86% of the CPU; FIFO replacement took 1,151 faults where clock and
second chance took 813, and the self-test reproduces Belady's anomaly; store buffering without
fences produced 413,318 weak outcomes in a million iterations and none with fences; and a kernel
stack overflow is caught by one shift of the stack pointer, before the trap path touches the
stack it cannot use.

Full tables, including page-fault costs, context-switch cost and group-commit throughput, are in
[RESULTS.md](RESULTS.md).

## 4. What the numbers do not show

A million paced orders with logging on, removing one source of interruption at a time. Three runs
each, median, lowest and highest in brackets:

| Configuration | Traps | p50, cycles | p99.9, cycles |
|---|---|---|---|
| Tick on, interrupts anywhere, memory on demand | 15,944 (15,086–15,957) | 3,754 | 2,719,269 (2,632,860–2,746,059) |
| ... memory pinned and pre-faulted | 12,010 (11,895–12,027) | 4,477 | 4,384,423 (2,478,331–5,418,675) |
| ... device interrupts on hart 0 only | 11,661 (11,399–11,734) | 4,473 | 2,382,561 (2,327,000–2,564,951) |
| ... tick stopped | 0 | 4,238 | 2,839,273 (2,073,066–3,036,348) |
| ... and 2 MiB pages | 0 | 4,057 | 1,968,287 (1,902,554–2,947,863) |

The traps fall to zero, monotonically, as each source is removed. **The tail does not improve by
more than the runs differ from one another, so this is not evidence that the kernel lowers tail
latency.** Nothing here contradicts the hypothesis either; the experiment simply cannot see it.

The reason is in the 60-second isolation run. The loop took no traps, but it was still stopped:
123,145 gaps, 1.4% of the wall clock, none of them with a trap inside. That is the host taking the
core away. Under QEMU a guest cycle counter measures the host, and the host's interference is
larger than the effect being looked for. Per-sample attribution agrees and is honest about it:
with the tick stopped, every sample above p99.9 is reported as unexplained, and with the tick on
the timer accounts for under 1% of them.

So the trap counts in this report are real — they are events the kernel saw, and they would be the
same on hardware — and the latencies are not evidence of anything. The project's central
measurement is therefore unfinished rather than finished and negative.

## 5. What is not done

| Phase | State |
|---|---|
| 0–8, kernel through engine | 93 of 93 steps, tested under QEMU |
| 9, real hardware | 0 of 9. Needs a board |
| 10, the comparison against default and tuned Linux | 0 of 8. The tools exist and have been run end to end under QEMU; they need a board's numbers |
| 11, write-up | 3 of 5. The article and the CV bullets should quote Phase 10 |

[BOARD.md](BOARD.md) is the recipe for the board: how to load the kernel over TFTP, the order in
which to bring things up, and what to check first. Three differences from QEMU are already handled
in code and tested by pretending: a core with no Sstc (the timer falls back to SBI `set_timer`), a
core that faults instead of setting the accessed and dirty bits, and a hart with no S-mode at all,
whose PLIC context has to be found through `interrupts-extended` rather than assumed. Known gaps
on hardware: there is no SD or eMMC driver, so the log cannot be exercised on a board; device
memory is mapped without Svpbmt attributes; and the engine times itself with `rdcycle`, which may
need to become `rdtime` on a core whose cycle counter stops in `wfi` or changes rate.

Two smaller things: the CI workflow is written but has never run on GitHub, and the engine is new
code. The sibling trading-engine project contained a plan and no engine, so `engine/` was written
to that plan's names and rules — paise as `int64`, caller-supplied timestamps, price-time
priority — and checked against its worked example.

## 6. Reproducing it

On Ubuntu 24.04 or WSL:

```sh
sudo apt install gcc-riscv64-unknown-elf clang lld qemu-system-misc opensbi \
                 gdb-multiarch device-tree-compiler make g++ python3
make test                  # the whole suite, headless, about a minute
make qemu                  # a shell: try  help,  noise 5 1,  engine n=1000000,  poweroff
make crashtest RUNS=1000   # a thousand power cuts
python3 tools/matrix.py run # the table in §4
sh tools/bigrun.sh         # ten million orders through both builds; needs 2.5 GB of scratch
```

The experiments are chosen by boot arguments, with no rebuild; the list is at the top of
[kernel/main.c](../kernel/main.c).

```sh
make qemu ARGS="isolate=1-3 tick=periodic"                            # the baseline
make qemu ARGS="sched=mlfq run=workload"                              # one program, then power off
make qemu ARGS="isolate=1-3 run=engine:n=1000000:rate=100000:log=1"
```

## 7. What was learned

The bugs worth remembering were all cases of something being quietly true instead of loudly wrong.

OpenSBI accepted the PMU's auto-start flag and left the counters stopped; they read as a plausible
zero, which looked like a kernel that took no TLB misses. A test now insists that the counter
moves. OpenSBI also resets a hart's PLIC context when it starts that hart, so device interrupts
vanished on the boots where the firmware happened not to choose hart 0 first; each hart now
programs its own context after it comes up. `li fp, 0` in the boot path destroyed the saved hart
id, because `fp` is `s0`. The first version of the latency attribution blamed the timer for almost
everything, simply because at 1 kHz a tick is always nearby — it was replaced by non-overlapping
per-order windows, a rule that a trap must have filled half a window to be blamed, inheritance for
an order that waited behind another, and an explicit "unexplained" bucket, which is what now
reports the host honestly.

The methodological lesson is the one in §4. The apparatus was built, rehearsed end to end, and
then found to be measuring the wrong machine. Saying so is more useful than a table of numbers
that would not survive the question "what was the host doing?".

## 8. Where things are

| Path | Contents |
|---|---|
| [README.md](../README.md) | What it is, what was checked, how to build |
| [DESIGN.md](DESIGN.md) | Memory map, traps, locking, the tickless protocol, the log format |
| [RESULTS.md](RESULTS.md) | Every measurement, with the method for each |
| [STATUS.md](STATUS.md) | All 115 steps of the plan, what implements each, and the test that checks it |
| [BOARD.md](BOARD.md) | What to do when the board arrives |
