# Design

## Memory map

| Virtual address | Contents |
|---|---|
| `0x0000000000010000` | User text, constants, data, then the heap |
| `0x0000001000000000` | `mmap` regions, each followed by an unmapped gap |
| `0x0000003ffffff000` | Top of user space; a 256 KiB stack below it, nothing below that |
| `0xffffffc000000000` | Direct map: physical address plus this constant. RAM and device registers |
| `0xffffffd000000000` | Kernel stacks, each in the upper half of a 32 KiB slot |
| `0xffffffe000000000` | The page-replacement experiment's window |
| `0xffffffff80000000` | The kernel image |

Every address space shares the upper half by copying 256 root entries, so a trap needs no
page-table switch. All of those entries exist before the first process does (`kvm_init`).

W^X holds everywhere. The direct map would be a way round it, since it covers the kernel's
text a second time, so the text and constants are read-only there as well.

Physical addresses, the hart count, the timebase and the interrupt wiring come from the device
tree. The kernel's own physical address comes from the program counter at boot.

## Boot

OpenSBI enters `_start` in S-mode with paging off. `boot.S` clears BSS, calls `early_map` for a
temporary table (an identity page, the direct map, the image), turns paging on and jumps high.
`kvm_init` then builds the real table and drops the identity map. Other harts are started with
SBI `hart_start` and repeat the short version.

Cpu numbers follow device-tree order, not boot order: cpu 0 is the housekeeper even when
another hart booted.

## Traps

`sscratch` tells the entry code where it came from. In user mode it holds the address of the
thread's trap frame, which sits at the top of its kernel stack; in the kernel it holds zero.

An overflowing kernel stack cannot be reported by pushing registers onto it. Because each stack
is the upper half of an aligned slot, bit 14 of a good stack pointer is 1 and bit 14 of an
overflowed one is 0. The entry code tests that bit before touching memory and, if it is clear,
moves to a per-hart emergency stack to report.

The trap frame holds the user's registers; `struct context` holds the kernel's callee-saved ones
across `swtch`. They are never mixed.

The kernel is compiled without floating point, so it cannot disturb a thread's FP registers.
They are saved only if `sstatus.FS` says the thread changed them.

`copyin` and `copyout` are the only code that runs with `sstatus.SUM` set. A fault inside them
that cannot be repaired resumes at `__ucopy_fail` and becomes an error code.

## The sfence.vma rule

| Change | Fence |
|---|---|
| One entry, in any direction including invalid to valid | That address, here |
| An entry other harts may have cached | Also an SBI remote fence to every hart in `mm->active` |
| `satp` | Everything but global entries |
| The kernel's table, during boot | Everything |

Unmapping takes two passes around a single shootdown: clear the valid bits, fence everywhere,
then free the frames. No frame is reused while a stale translation to it could exist.

## Locks

Spinlocks keep interrupts off while held. The order is:

    caller's lock -> wait queue -> proc -> run queue
                                        -> timers
    proctree -> childq -> proc
    mm -> buddy          kmalloc -> buddy

Never two run queues, and never two procs. Debug builds record every "taken while holding" pair
by lock name and panic on the first cycle, whether or not it deadlocked that time.

Anything that waits for a device uses a sleeplock. `p->lock` is held across `swtch` in both
directions, so no hart can run a thread whose registers are still being saved elsewhere.

## Scheduling

A policy is a name and six functions (`struct sched_policy`): `enqueue`, `dequeue`, `pick`,
`tick`, `charge` and `preempts`. `sched.c` does the rest. All three policies bill elapsed time
from the `time` CSR and not whole ticks. That is what defeats a thread that yields just before
its slice ends under MLFQ, and what makes stride's shares exact.

## Isolation

`isolate=1-3` makes cpu 0 the housekeeper. Each guarantee is a refusal made at the point of decision:

| Source of jitter | What refuses it |
|---|---|
| Other threads | `place()` uses affinity, which excludes isolated harts unless a thread names one |
| Load balancing | `steal()` skips isolated harts as both thief and victim |
| Device interrupts | `plic.c` enables sources in cpu 0's context only |
| Timers | One sorted list, serviced by cpu 0 alone |
| Page faults | `pin()` populates every region and marks the space pinned |
| TLB shootdowns | A pinned space refuses `munmap`, shrinking and `fork` |
| Deferred work | `defer()` queues to a thread on cpu 0; freeing an address space goes there |
| The tick | `tick_wanted()`, below |

### Stopping the tick, and starting it again

With `tick=full` an isolated hart stops its timer when its run queue is empty and one thread is
running. The danger is a second thread arriving just as it decides to stop. Both sides decide
under the run-queue lock:

- the hart reads its queue length and sets `tick_on` (`timer_update`)
- a waker adds the thread and then reads `tick_on` (`sched_enqueue`)

Whichever goes second sees the other. Either the hart sees the thread and keeps ticking, or the
waker sees the tick stopped and sends an IPI, and the IPI handler runs `timer_update` again.
`user/tests/isotest.c` wakes a thread every 5 ms beside a spinning one to prove it.

With no tick, CPU time cannot be sampled, so it is measured at every kernel entry and exit.

### What the tracer cannot see

The tracer records traps into S-mode. An SBI remote fence interrupts its target in **M-mode**:
the hart loses the time and the tracer records nothing. `tlb_shootdown` therefore counts
shootdowns against each target itself. The noise benchmark would still see the gap.

## Storage

The disk has a label, a file system partition and a raw log partition. The file system is
OSTEP's very simple one and is not journaled. Anything that must survive a crash goes in the log.

### The order log

    sector 0, 1   two superblocks, written alternately
    sector 8 on   [record][record]...[zeroes to the end of the sector][commit marker]  ...

| Record header, 32 bytes | |
|---|---|
| `magic`, `crc` | u32, u32. CRC32C of the header (with `crc` zero) and the payload |
| `seq` | u64, one more than the last record's |
| `len`, `type`, `epoch`, `pad` | u32 each |

Commit writes the records, flushes, writes the marker, flushes, and only then returns. The
marker has a sector to itself and the next batch starts in a fresh one, so no later write can
tear a sector that has already been promised.

Recovery reads from the checkpoint and stops at the first thing that fails to verify. Records
with no marker after them were never acknowledged and are dropped.

Each mount starts a new **epoch**. After a crash, the space past the recovered tail can still
hold good records from the abandoned batch, with the very sequence numbers about to be reused.
Epochs may not go backwards, so those can never be taken for new ones.

### Testing it

Killing QEMU is a real interruption, but the host keeps whatever it had written, so it never
reorders anything. `fault=N` holds every write in RAM until a flush and, at request N, keeps,
loses or tears each one at random. `tools/crashtest.py` uses both, reads the image with its own
parser, and checks the kernel's recovery against that. With the flushes removed it fails every
time, as it should.

## The engine

`engine/` knows nothing about either operating system. The book allocates in its constructor and
never again. Prices index an array, a three-level bitmap finds the next occupied price, and a
hash table without tombstones maps ids to orders.

The two harts share only two rings. Producer and consumer indexes have their own cache lines.

Cycle counters on different harts need not agree, so `calibrate()` bounces timestamps between
them and corrects for the offset. Half the fastest round trip bounds the error.

Each slow order is attributed by dividing the engine's time into windows that never overlap, one
per order. A trap is blamed only if it filled at least half of its window, and an order that
mostly waited behind another inherits that one's cause. Whatever is left is reported as unexplained.

## Where this departs from the plan

- **Embedded programs stay.** The plan deletes them once the file system works. The file system is
  searched first, but a board with no virtio disk still needs something to run.
- **The kernel is built with `rv64imac`**, not `rv64gc`, so the compiler cannot use FP registers.
- **Clock and second chance evict identically.** They are one policy in two data structures, and the
  self-test asserts it.

## Things that went wrong

- OpenSBI resets a hart's PLIC context whenever it starts that hart. Device interrupts vanished on
  boots where hart 0 was not first. Each hart now programs its own context once it is running.
- OpenSBI accepted the PMU's auto-start flag and left the counters stopped. They read as zero, which
  looked like "no TLB misses". They are now started explicitly, and a test insists that they move.
- `li fp, 0` destroyed the saved hart id: `fp` is `s0`.
- The first attribution blamed the timer for everything, because a tick comes every millisecond and
  so is always nearby.
