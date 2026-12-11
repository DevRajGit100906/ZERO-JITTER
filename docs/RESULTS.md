# Results so far

All of this ran under **QEMU 8.2.2** in WSL2 on an Intel Core Ultra 7 255H. Compilers: GCC 13.2.0
for the kernel, clang 18.1.3 for the engine.

Events the kernel counts (traps, faults, switches) are as true here as on a board. Times are not:
they include whatever Windows, WSL and QEMU were doing. There are no board results yet.

## Isolation

`noise` runs a pinned polling loop on cpu 1 while cpu 0 reads its trap counters.

| `isolate=1-3`, 1,000 Hz, 3 s | Traps on cpu 1 | Traps on cpu 0 |
|---|---|---|
| `tick=periodic` | 2,979 | 3,091 |
| `tick=idle` | 2,970 | 122 |
| `tick=full` | **0** | 122 |
| `tick=full`, for 60 s | **0** | 2,382 |

In the 60-second run the loop was still interrupted: 123,145 gaps, 1.4% of the time, none with a
trap inside. That is the host taking the core away, and the reason latencies have to wait for a board.

## The engine, one change at a time

A million orders at 100,000 a second with the log on. Release build, three runs each. Median, with
the lowest and highest run in brackets. `python3 tools/matrix.py run` repeats it.

| Configuration | Traps on the engine's hart | p50, cycles | p99.9, cycles |
|---|---|---|---|
| `zj-tick-allirq-4k` | 15,944 (15,086-15,957) | 3,754 | 2,719,269 (2,632,860-2,746,059) |
| `zj-tick-allirq-4k-pin` | 12,010 (11,895-12,027) | 4,477 | 4,384,423 (2,478,331-5,418,675) |
| `zj-tick-4k` | 11,661 (11,399-11,734) | 4,473 | 2,382,561 (2,327,000-2,564,951) |
| `zj-full-4k` | 0 | 4,238 | 2,839,273 (2,073,066-3,036,348) |
| `zj-full-2m` | 0 | 4,057 | 1,968,287 (1,902,554-2,947,863) |

The traps fall to zero. The tail does not improve by more than the runs differ from each other, so
**this is not evidence that the kernel lowers tail latency**. The attribution agrees: with the tick
stopped, all of the samples above p99.9 are unexplained, meaning the host. With it on, the timer
accounts for under 1% of them.

![Latency distributions under QEMU: the five configurations overlap](qemu-ccdf.svg)

## Determinism and recovery

| Test | Result |
|---|---|
| 10,000,000 orders, seed 1 | 13,394,322 events, CRC32C `00d3c55e`, book digest `b52e833f866f2209`, the same on Linux and here |
| Event logs compared with `cmp` | 642,927,456 bytes, identical |
| Book rebuilt from the order log | Same digest, every logged event reproduced |
| The same after a power cut part way through a run | An exact prefix of the orders, and the right book for it |
| Fast book against a `std::map` reference | 1,000,000 random commands, every event equal |
| 1,000 crashes, half killed, half fault-injected | 0 failures |
| 40 injected crashes with the flushes removed | 40 caught |

## Schedulers

One workload on one hart (`run=workload`). Averages in milliseconds.

| | Round robin | MLFQ | Stride |
|---|---|---|---|
| Short job, response | 28.1 | 0.2 | 0.1 |
| Short job, turnaround | 34.6 | 6.5 | 5.3 |
| I/O-like job, turnaround | 1,179 | 470 | 557 |
| CPU-bound job, turnaround | 1,322 | 1,642 | 1,691 |
| Job that yields just before its slice ends, turnaround | 1,607 | 1,750 | 1,751 |

As OSTEP predicts: MLFQ answers short jobs at once and the long ones pay for it, and yielding early
does not cheat it. Stride also answers short jobs quickly, because a new arrival starts level with
the thread that is furthest behind.

Stride with 1:2:3 tickets gave 16.82%, 33.30% and 49.86% of the CPU, against 16.67%, 33.33% and 50%.

## Page faults

Touching 32 MiB, one byte per 4 KiB page. Cycles per touch.

| Mapping | Faults | Mean | p50 | p99.9 |
|---|---|---|---|---|
| 4 KiB, on demand | 8,192 | 29,791 | 25,854 | 426,260 |
| 4 KiB, pre-faulted | 0 | 723 | 472 | 1,178 |
| 2 MiB, on demand | 16 | 3,866 | 428 | 1,679,778 |
| 2 MiB, pre-faulted | 0 | 672 | 432 | 1,064 |

2 MiB pages take 512 times fewer faults but each one clears 2 MiB, which is why the worst
p99.9 in the table belongs to a mapping that looks cheap on average. QEMU's own TLB works in 4 KiB
pages whatever the guest maps, so the benefit of 2 MiB pages to the TLB is invisible here.

## Page replacement

6,000 references to 96 pages in 48 frames, 20 microseconds per simulated disk transfer.

| Policy | Faults | Write-backs |
|---|---|---|
| FIFO | 1,151 | 646 |
| Clock | 813 | 301 |
| Second chance | 813 | 301 |

## Weak memory

A million iterations of each litmus test.

| Test | No fences | With fences |
|---|---|---|
| Message passing | 0 | 0 |
| Store buffering | **413,318** | 0 |

The plan expected weak outcomes to be rare on an x86 host. For store buffering they are common: x86
permits that one reordering, and QEMU passes the loads and stores straight through. Message passing
cannot go wrong on x86, so seeing zero says nothing about whether those fences are needed.

## Group commit

64-byte records, two flushes per commit, onto a file on the host.

| Records per commit | Records per second | p50 commit |
|---|---|---|
| 1 | 586 | 1.6 ms |
| 16 | 7,115 | 2.0 ms |
| 256 | 119,162 | 2.0 ms |
| 1,024 | 246,297 | 3.9 ms |
