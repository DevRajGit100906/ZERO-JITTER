# Status against the plan

93 of the 115 steps are done and tested under QEMU, and 3 more are written. The other 19 need a
board or depend on its numbers. "Suite" means `make test`; names in quotes are its cases.

| Phase | Done | Outstanding |
|---|---|---|
| 0 to 8 | 93 of 93 | none |
| 9, real hardware | 0 of 9 | all of it; see [BOARD.md](BOARD.md) |
| 10, measurement | 0 of 8 | all of it. The tools exist and have been run end to end under QEMU |
| 11, write-up | 3 of 5 | the article and the CV bullets, which should come from Phase 10's numbers |

## Phase 0: the bare machine

| Step | Where | Checked by |
|---|---|---|
| 0-1 Toolchain | README | CI installs the same packages |
| 0-2 Read the device tree | `make dtb` | by hand |
| 0-3 Linker script | `linker.ld` | every boot |
| 0-4 boot.S | `kernel/boot.S` | every boot, on any first hart |
| 0-5 SBI console | `sbi.c` | output before the UART is up |
| 0-6 Device tree parser | `fdt.c` | "banner from the device tree" |
| 0-7 UART, kprintf | `uart.c`, `printf.c` | self-test "printf and crc32c" |
| 0-8 panic, backtrace | `printf.c` | "null write panics with a backtrace" |
| 0-9 Power off | `sbi.c` | every test |
| 0-10 Makefile | `Makefile` | the suite |

## Phase 1: traps and the tick

| Step | Where | Checked by |
|---|---|---|
| 1-1 Trap entry | `trap.S` | everything |
| 1-2 Decode scause | `trap.c` | self-test "exceptions report their cause" |
| 1-3 Trigger each exception | `selftest.c`, `usertests.c` | seven in the kernel, eleven from user mode. Access faults (5, 7) are decoded but QEMU gives no easy way to raise one |
| 1-4 SBI timer | `timer.c` | "in-kernel tests, isolated, SBI timer" |
| 1-5 Periodic tick, jiffies | `timer.c` | "tick count every second, histogram on Ctrl-T" |
| 1-6 PLIC | `plic.c` | every disk and console interrupt |
| 1-7 UART receive | `uart.c` | "shell: typed input" |
| 1-8 Trap tracer | `trace.c` | Ctrl-T; used by `noise` and `engine` |
| 1-9 make test | `tools/runtests.py` | |

## Phase 2: memory

| Step | Where | Checked by |
|---|---|---|
| 2-1, 2-2 Frames, buddy, poisoning | `buddy.c` | self-test "buddy allocator" |
| 2-3 Sv39 walker | `vm.c` | self-test "address spaces and W^X" |
| 2-4 Higher half | `boot.S`, `vm.c` | every boot |
| 2-5 Direct map | `kvm_init` | "in-kernel tests, 4 GiB, gigapage mappings" |
| 2-6 Permissions | `kvm_init` | no W+X page, checked by walking the table; "text is not writable" |
| 2-7 Guard pages | `layout.h`, `trap.S` | "stack overflow hits the guard page" |
| 2-8 A and D bits | `fault_one`, `pager_fault` | "a core like the U74", where the hardware does not set them |
| 2-9 Fence rule | `riscv.h`, DESIGN.md | user test "tlb shootdown" |
| 2-10 Kernel heap | `kalloc.c` | self-test "kmalloc", which prints fragmentation |
| 2-11 Fault benchmark | `user/faultbench.c` | "page faults and dTLB misses are counted" |
| 2-12 Page replacement | `swap.c` | self-test "page replacement", including Belady's anomaly; `bench=paging` |

## Phase 3: processes

| Step | Where | Checked by |
|---|---|---|
| 3-1 Process structure | `kernel.h`, `proc.c` | user tests |
| 3-2 swtch | `swtch.S` | "context switch cost is measured" |
| 3-3 User layout | `layout.h`, `user.ld` | user tests |
| 3-4 Entering user mode | `trap.S` | user tests |
| 3-5 System call ABI | `syscall.c`, `abi.h` | user tests |
| 3-6 copyin, copyout | `ucopy.S`, `vm.c` | user test "bad pointers are refused" |
| 3-7 ELF loader | `elf.c` | "user tests, no disk" |
| 3-8 System calls | `syscall.c` | user tests |
| 3-9 Copy-on-write | `mm_fork`, `fault_one` | user test "copy-on-write" |
| 3-10 User library | `ulib.c`, `crt0.S` | user tests |
| 3-11 Shell | `sh.c` | "shell: typed input" |
| 3-12 Kill, don't crash | `trap.c` | user test "bad accesses kill only the process" |

## Phase 4: scheduling

| Step | Where | Checked by |
|---|---|---|
| 4-1 Round robin, switch cost | `sched/rr.c`, `switchbench.c` | "context switch cost is measured" |
| 4-2 Interface | `sched/sched.c` | `sched=` |
| 4-3 MLFQ | `sched/mlfq.c` | "schedulers behave as OSTEP predicts", including a thread that tries to cheat |
| 4-4 Stride | `sched/stride.c` | "stride shares CPU 1:2:3" |
| 4-5 Timer list | `timer.c` | self-test "timers" |
| 4-6, 4-7 Workload and metrics | `workload.c` | "schedulers behave as OSTEP predicts" |
| 4-8 1:2:3 | `stride.c` | "stride shares CPU 1:2:3" |

## Phase 5: multicore

| Step | Where | Checked by |
|---|---|---|
| 5-1 Start harts | `smp.c` | every boot |
| 5-2, 5-3 Spinlock, interrupts | `lock.c` | self-test "spin, ticket and mcs locks" |
| 5-4 Ticket, MCS, benchmark | `zj/locks.h`, `lockbench.c` | "locks keep count, 4 harts" |
| 5-5 Lock-order checker | `lock.c` | "lock-order inversion is caught"; on for the whole suite |
| 5-6 Sleep locks, condvars, semaphores | `sync.c` | self-test "bounded buffer, twice" |
| 5-7 Bounded buffer twice | `selftest.c` | the same |
| 5-8 Run queues, balancing, IPIs | `sched.c` | user test "load balancing" |
| 5-9 Shootdown | `vm.c` | user test "tlb shootdown"; timed in the self-test |
| 5-10 Litmus tests | `litmus.c` | "litmus: fences forbid weak outcomes" |

## Phase 6: isolation

| Step | Where | Checked by |
|---|---|---|
| 6-1 isolate= | `isolate.c` | "isolation under pressure" |
| 6-2 Affinity | `proc_affinity`, `place` | the same: twelve busy processes, none on an isolated hart |
| 6-3 Devices to hart 0 | `plic.c` | the same: no device interrupt elsewhere |
| 6-4 Deferred work | `defer` | address spaces are freed on hart 0 |
| 6-5 Tickless idle | `timer.c` | "tickless idle quiets hart 0 only" |
| 6-6 Full tickless | `timer.c` | "isolated hart: zero traps in 10 s" |
| 6-7 Restarting the tick | `sched_enqueue`, `timer_update` | "isolation under pressure": 40 wake-ups beside a spinner |
| 6-8 Accounting | `trap.c`, `sched.c` | `ps` on a tickless hart |
| 6-9 Pin and pre-fault | `mm_pin` | user test "pin" |
| 6-10 No shootdowns | `mm_unmap`, `mm_fork` | user test "pin" |
| 6-11 Noise benchmark | `noise.c` | three cases in the suite |
| 6-12 Compare the modes | RESULTS.md | the same |

## Phase 7: persistence

| Step | Where | Checked by |
|---|---|---|
| 7-1, 7-2, 7-3 virtio-blk | `virtio_blk.c` | self-test "virtio-blk", polled and by interrupt |
| 7-4 Buffer cache | `bcache.c` | suite, in both write modes |
| 7-5 File system | `fs.c`, `mkdisk.py` | user test "files". The embedded programs were kept; DESIGN.md says why |
| 7-6, 7-7, 7-8 Log, commit, recovery | `olog.c` | self-test "order log recovery"; the crash tester |
| 7-9 Group commit | `logbench.c` | RESULTS.md |
| 7-10 Fault injection | `blk.c` | the crash tester |
| 7-11 Crash tester | `crashtest.py` | 1,000 runs, 0 failures; `--broken` proves it can fail |

## Phase 8: the engine

| Step | Where | Checked by |
|---|---|---|
| 8-1, 8-2 Freestanding C++ | `engine/`, `cxxrt.cpp` | "engine: identical log, zero traps, rebuild, crash" |
| 8-3 Rings | `spsc_ring.hpp` | the same |
| 8-4 Producer | `stream.hpp`, `bench.hpp` | the same. A generated stream; there was no recorded day to replay |
| 8-5 Pinned engine | `user/engine.cpp` | the same |
| 8-6 Events to the log | `user/engine.cpp` | the same |
| 8-7 Timestamps | `bench.hpp` | the same |
| 8-8 Byte-identical logs | `tools/bigrun.sh` | 10,000,000 orders |
| 8-9 Rebuild after a crash | `engine rebuild` | the same, both after a clean shutdown and after a power cut |

The trading-engine project had no engine code when this was written. `engine/` is new, and follows
the names and rules in that project's plan so that it can be used there.

## Phase 11: write-up

| Step | State |
|---|---|
| 11-1 README | Written. It leads with trap counts, because there is no CCDF from a board yet |
| 11-2 Design document | Written |
| 11-3 CI | Written. It has not run on GitHub yet |
| 11-4 Article | Waiting for Phase 10 |
| 11-5 CV bullets | Waiting for Phase 10 |
