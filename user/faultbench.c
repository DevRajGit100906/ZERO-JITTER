/* What a page fault costs: touch the same region demand-paged and pre-faulted, with
 * 4 KiB pages and with 2 MiB pages. The first jitter source to be removed, measured
 * before it is. The probe touches one byte per 4 KiB and times each touch. */
#include "ulib.h"

#define REGION (32UL << 20)
#define TOUCHES (REGION / 4096)
static uint32_t lat[TOUCHES];

static void run(const char *what, int flags)
{
    struct zj_sysinfo a, b;
    uint64_t m0 = 0, m1 = 0;
    volatile char *p = mmap(REGION, flags);
    if (!p) die("faultbench: out of memory\n");
    sysinfo(&a);
    pmu(ZJ_PMU_DTLB_STORE_MISS, &m0);
    uint64_t start = rdcycle();
    for (size_t i = 0; i < TOUCHES; i++) { uint64_t t = rdcycle(); p[i * 4096] = 1; lat[i] = (uint32_t)(rdcycle() - t); }
    uint64_t total = rdcycle() - start;
    pmu(ZJ_PMU_DTLB_STORE_MISS, &m1);
    sysinfo(&b);
    uint64_t faults = b.vm_faults - a.vm_faults;
    sort_u32(lat, TOUCHES);
    printf("%-20s %7lu %9lu %9u %9u %9u %10u %9lu\n", what, faults, total / TOUCHES, lat[TOUCHES / 2],
           lat[TOUCHES * 99 / 100], lat[TOUCHES * 999 / 1000], lat[TOUCHES - 1], m1 - m0);
    munmap((void *)p, REGION);
}

int main(void)
{
    uint64_t v;
    affinity(1);
    memset(lat, 0, sizeof lat);
    printf("touching %lu pages; cycles per touch\n%-20s %7s %9s %9s %9s %9s %10s %9s\n", TOUCHES, "mapping", "faults", "mean", "p50",
           "p99", "p99.9", "max", "dTLB miss");
    run("4 KiB, demand", 0);
    run("4 KiB, pre-faulted", ZJ_MAP_POPULATE);
    run("2 MiB, demand", ZJ_MAP_HUGE);
    run("2 MiB, pre-faulted", ZJ_MAP_HUGE | ZJ_MAP_POPULATE);
    if (pmu(ZJ_PMU_DTLB_STORE_MISS, &v)) printf("(this core exposes no dTLB store-miss event)\n");
    if (!v) printf("FAULTBENCH FAIL: the dTLB counter never moved\n");
    return 0;
}
