# Moving to a board

None of this has been tried on real hardware. The kernel reads its addresses from the device tree and
has code for what is known to differ, but expect to find bugs, most likely missing fences.

## Already handled, untested on a board

- **No Sstc** (VisionFive 2): the timer falls back to SBI `set_timer`. `timer=sbi` forces the same
  path on QEMU, and `make test` also boots a core with no Sstc at all.
- **A hart with no S-mode** (the JH7110's hart 0): cpus without an `mmu-type` are skipped, and PLIC
  contexts are matched through `interrupts-extended`, not assumed to be 2h+1.
- **The DesignWare UART**: `reg-shift` and `reg-io-width` are honoured.
- **Loading**: `build/kernel.bin` starts with the RISC-V Linux Image header, so U-Boot's `booti` takes it.
- **No virtio disk**: programs are embedded in the kernel image.
- **Accessed and dirty bits**: set in software if the core faults instead of setting them. Tested on
  QEMU with the hardware support switched off.

## Loading over TFTP

Connect a 3.3 V USB-serial adapter to the debug UART at 115200 baud and boot the vendor's image once,
to prove the cable. Then, at the U-Boot prompt:

```
setenv bootargs isolate=1-3 run=noise:60:1
dhcp ${kernel_addr_r} kernel.bin
booti ${kernel_addr_r} - ${fdtcontroladdr}
```

Check that the banner's timebase matches the board's manual (4 MHz on the JH7110). If it is wrong,
every duration will be scaled.

## Order of work

1. `run=echo:hello`, then `selftest`, then `run=usertests`.
2. `run=litmus:10000000`. Message passing without fences can fail here; on x86 it never could.
3. `run=faultbench`. The dTLB column should now differ between 4 KiB and 2 MiB pages. If the counters
   are missing, the core's events may need raw event codes in `kernel/pmu.c`.
4. `run=noise:60:1` with `isolate=1-3`. Zero traps, and now the gap lengths mean something.
5. `python3 tools/matrix.py args` prints one set of boot arguments per configuration. Boot each at
   least three times, saving the console to a file. Without a disk, drop `:log=1`.
6. Boot Linux on the same board and run `bench/linux/matrix.sh`. Its header explains the reboots.
7. `python3 tools/matrix.py table zj/*.log linux/*.log` for the table, and `tools/plot_ccdf.py` with
   the same files for the chart.

Fix the clock frequency first, and record it. A governor that changes it mid-run invalidates the run.

## Known gaps

- There is no SD card or eMMC driver, so the order log and its latency cannot be measured on a board.
- Device memory is mapped with no Svpbmt attributes. Cores that need them for MMIO will misbehave.
- The engine is timed with `rdcycle`. If the core's counter stops in `wfi` or changes rate with the
  clock, use `rdtime` instead and say so beside the numbers.
