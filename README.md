# Zero-Jitter

A small RISC-V kernel built to answer one question: how much of a matching engine's tail
latency is the operating system's doing, and what is left once the OS gets out of the way?

It boots on QEMU with processes, virtual memory, multicore scheduling, a file system and a
crash-consistent log. It can also dedicate a hart to a single thread and then leave that hart
alone: no timer tick, no device interrupts, no page faults, no TLB shootdowns. The thread it
was built for is a C++20 matching engine.

## Where it stands

Everything through running the engine works and is tested under QEMU. **The latency comparison
has not been done yet.** It needs a physical RISC-V board, because a latency measured under
QEMU describes the laptop's scheduler and not this kernel. The trap counts below are real
either way: they are events the kernel saw, not times.

| What was checked, under QEMU | Result |
|---|---|
| Traps on an isolated hart in 60 s of a polling loop, tick stopped | **0** |
| The same loop for 3 s with a conventional 1,000 Hz tick | 2,979 |
| 10,000,000 orders through the engine on an isolated hart | 0 traps, 0 allocations |
| Its 643 MB event log against the same engine built for Linux | byte-identical |
| The book rebuilt from the order log afterwards | identical |
| 1,000 power cuts during logging | every one recovered an exact prefix, nothing acknowledged was lost |
| The same test with the log's flushes removed | 40 of 40 caught |

Removing one source of interruption at a time, over a million paced orders with logging on
(traps on the engine's hart, median of three runs):

| Configuration | Traps |
|---|---|
| Tick on, any hart takes device interrupts, memory faulted in on demand | 15,944 |
| ... memory pinned and pre-faulted | 12,010 |
| ... device interrupts on hart 0 only | 11,661 |
| ... tick stopped | 0 |

More in [docs/RESULTS.md](docs/RESULTS.md), including what QEMU can and cannot show.

## Build and run

On Ubuntu 24.04, or WSL:

```sh
sudo apt install gcc-riscv64-unknown-elf clang lld qemu-system-misc opensbi gdb-multiarch device-tree-compiler make g++ python3
make qemu      # boots to a shell; try help, noise 5 1, engine n=1000000, poweroff
make test      # every test, headless, about a minute
```

`make crashtest RUNS=1000` cuts the power a thousand times. `make qemu-gdb` waits for a
debugger. Boot arguments select the experiment, with no rebuild:

```sh
make qemu ARGS="isolate=1-3 tick=periodic"                          # the baseline
make qemu ARGS="sched=mlfq run=workload"                            # one program, then power off
make qemu ARGS="isolate=1-3 run=engine:n=1000000:rate=100000:log=1"
```

The full list is at the top of [kernel/main.c](kernel/main.c).

## Finding your way around

| Path | What is there |
|---|---|
| `kernel/` | The kernel, C11 and a little assembly. Start with `boot.S`, `main.c`, `trap.S`, `trap.c` |
| `kernel/sched/` | The mechanism (`sched.c`) and three policies behind one interface |
| `kernel/timer.c`, `isolate.c` | The point of the project: when a hart may stop ticking, and who does its chores |
| `user/` | A small C library, the shell, benchmarks and tests |
| `engine/` | The order book, the rings and the measured loop. The same files build for Linux |
| `bench/linux/` | The Linux build, its tests, and the script for the Linux half of the comparison |
| `tools/` | Disk images, the test runner, the crash tester, the tables and the plot |

- [docs/REPORT.md](docs/REPORT.md): the report — the question, what was built, what the numbers show and what they do not
- [docs/DESIGN.md](docs/DESIGN.md): memory map, trap path, locking, the tickless protocol, the log format
- [docs/STATUS.md](docs/STATUS.md): all 115 steps of the plan, what does each, and how it was checked
- [docs/BOARD.md](docs/BOARD.md): what to do when the board arrives
