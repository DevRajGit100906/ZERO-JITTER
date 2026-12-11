/* Boot, then the init thread: storage, then whatever the boot arguments ask for.
 *
 *   isolate=1-3  sched=rr|mlfq|stride  tick=periodic|idle|full  hz=1000  irqaff=all
 *   run=prog:arg:arg   run one program, then power off with its exit status
 *   selftest           run the in-kernel tests, then power off
 *   bench=paging       the page-replacement comparison
 *   crash=WHAT         die on purpose (stack, null, wx, lockorder), to test panic()
 *   heartbeat          print every hart's tick count once a second
 *   bcache=wt|wb  olog=noflush  fault=N  faultseed=S  disk=polled  timer=sbi */
#include "kernel.h"

static void spawn_and_wait(char *const argv[], int *status)
{
    int pid = proc_spawn(argv[0], argv);
    if (pid < 0) { kprintf("init: cannot run %s: error %d\n", argv[0], pid); *status = 127; return; }
    while (proc_wait(status, NULL) != pid) ;    /* orphans are reaped on the way */
}

static void heartbeat(void *arg)
{
    (void)arg;
    for (;;) {
        sleep_ms(1000);
        kprintf("[%lu ms] jiffies %lu, ticks taken:", time_to_us(rdtime() - boot_time) / 1000, jiffies());
        for (int i = 0; i < machine.ncpu; i++) kprintf(" cpu%d %lu", i, cpus[i].st.ticks);
        kprintf("\n");
    }
}

static void init_main(void *arg)
{
    (void)arg;
    static char line[200];
    char v[16], *argv[MAXARG + 1];
    int status = 0;

    defer_init();
    file_init();
    blk_init();
    if (virtio_blk_init()) {
        if (bootarg("disk", v, sizeof v) && !strcmp(v, "polled")) virtio_blk_set_polled(true);
        bcache_init();
        if (fs_init()) olog_init();
    }
    if (bootarg("heartbeat", NULL, 0)) kthread_create(heartbeat, NULL, "heartbeat", 1);
    if (bootarg("crash", v, sizeof v)) selftest_crash(v);
    if (bootarg("selftest", NULL, 0)) {
        int failures = selftest_run();
        kprintf("SELFTEST %s\n", failures ? "FAIL" : "PASS");
        sbi_shutdown(failures != 0);
    }
    if (bootarg("bench", v, sizeof v) && !strcmp(v, "paging")) {
        proc_affinity(1);
        pager_bench();
        sbi_shutdown(false);
    }
    if (bootarg("run", line, sizeof line)) {
        int n = 0;
        for (char *s = line; *s && n < MAXARG;) {
            argv[n++] = s;
            while (*s && *s != ':') s++;
            if (*s) *s++ = 0;
        }
        argv[n] = NULL;
        spawn_and_wait(argv, &status);
        bcache_sync();
        kprintf("EXIT %s %d\n", argv[0], status);
        sbi_shutdown(status != 0);
    }
    kprintf("programs:"); initfs_list();
    for (;;) {
        char *sh[] = { "sh", NULL };
        spawn_and_wait(sh, &status);
        if (status == 127) sbi_shutdown(true);
        kprintf("init: shell exited, starting another (poweroff to stop)\n");
    }
}

void kmain(u32 hartid, u64 dtb_pa, u64 kernel_pa)
{
    static struct cpu early;                    /* until the device tree says which cpu we are */
    early.hartid = hartid;
    set_mycpu(&early);
    crc32c_init();
    machine.kernel_pa = kernel_pa;
    fdt_parse(dtb_pa);
    int me = -1;
    for (int i = 0; i < machine.ncpu; i++) if (machine.cpu[i].hartid == hartid) me = i;
    if (me < 0) panic("boot hart %u is not in the device tree", hartid);
    set_mycpu(&cpus[me]);
    cpus[me].id = me; cpus[me].hartid = hartid;

    buddy_init();
    kvm_init();                                 /* MMIO is mapped from here, so the UART works */
    uart_init();
    kprintf("\nZero-Jitter on %s\n", machine.model);
    kprintf("boot hart %u, %d harts, %lu MiB RAM at %lx, timebase %u Hz\n", hartid, machine.ncpu,
            machine.ram_size >> 20, machine.ram_base, machine.timebase);

    kmalloc_init();
    smp_init();
    trap_init();
    isolate_init();
    sched_init();
    timer_init();
    trace_init();
    plic_init();
    pmu_init();
    pmu_init_hart();
    proc_init();
    uart_enable_rx();
    kprintf("kernel at %lx, uart %lx irq %u, plic %lx, %d virtio slots, timer by %s\n", machine.kernel_pa,
            machine.uart.base, machine.uart.irq, machine.plic.base, machine.nvirtio,
            machine.cpu[0].sstc ? "stimecmp" : "sbi");
    smp_start();
    kprintf("sched=%s tick=%s hz=%u isolated=%x online=%x args: %s\n", policy->name,
            (const char *[]){ "periodic", "idle", "full" }[tick_mode], tick_hz, isolated_mask, online_mask, machine.bootargs);

    kthread_create(init_main, NULL, "init", 0);
    run_on_stack(mycpu()->schedsp, scheduler);
}
