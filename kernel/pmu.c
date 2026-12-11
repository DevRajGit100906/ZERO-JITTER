/* Hardware performance counters through the SBI PMU extension: TLB and cache misses,
 * the evidence for tail samples no trap explains. Not every core has every event. */
#include "kernel.h"

#define HW(code) (code)                                         /* type 0: general events */
#define HWCACHE(id, op, res) (1UL << 16 | (id) << 3 | (op) << 1 | (res))    /* type 1 */

static const u64 event_idx[ZJ_PMU_NR] = {
    [ZJ_PMU_DTLB_LOAD_MISS]  = HWCACHE(3UL, 0UL, 1UL),
    [ZJ_PMU_DTLB_STORE_MISS] = HWCACHE(3UL, 1UL, 1UL),
    [ZJ_PMU_ITLB_MISS]       = HWCACHE(4UL, 0UL, 1UL),
    [ZJ_PMU_CACHE_MISS]      = HW(4UL),
    [ZJ_PMU_BRANCH_MISS]     = HW(6UL),
};
static u64 counter_mask;
static int csr_of[NCPU][ZJ_PMU_NR];                             /* 0 means not available */

void pmu_init(void)
{
    if (!sbi_probe(SBI_EXT_PMU)) return;
    long n = sbi_call(SBI_EXT_PMU, 0, 0, 0, 0, 0, 0, 0).value;
    counter_mask = n >= 64 ? ~0UL : (1UL << n) - 1;
}

void pmu_init_hart(void)
{
    if (!counter_mask) return;
    for (int e = 0; e < ZJ_PMU_NR; e++) {
        /* Ask the firmware for any counter that can count this, cleared. Start it with a
         * separate call: OpenSBI accepts the auto-start flag here but, at least on QEMU,
         * leaves the counter stopped, and a stopped counter reads as a believable zero. */
        struct sbiret r = sbi_call(SBI_EXT_PMU, 2, 0, counter_mask, 2, event_idx[e], 0, 0);
        if (r.error || sbi_call(SBI_EXT_PMU, 3, (u64)r.value, 1, 0, 0, 0, 0).error) continue;
        struct sbiret info = sbi_call(SBI_EXT_PMU, 1, (u64)r.value, 0, 0, 0, 0, 0);
        if (!info.error && info.value >= 0) csr_of[mycpu()->id][e] = (int)(info.value & 0xfff);
    }
}

static u64 read_counter(int csr)                                /* csrr takes only constants */
{
    switch (csr) {
#define C(n) case n: return csr_read(n);
    C(0xc03) C(0xc04) C(0xc05) C(0xc06) C(0xc07) C(0xc08) C(0xc09) C(0xc0a) C(0xc0b) C(0xc0c)
    C(0xc0d) C(0xc0e) C(0xc0f) C(0xc10) C(0xc11) C(0xc12) C(0xc13) C(0xc14) C(0xc15) C(0xc16)
    C(0xc17) C(0xc18) C(0xc19) C(0xc1a) C(0xc1b) C(0xc1c) C(0xc1d) C(0xc1e) C(0xc1f)
#undef C
    default: return 0;
    }
}

int pmu_read(int event, u64 *value)                             /* this hart's count */
{
    if (event < 0 || event >= ZJ_PMU_NR) return -ZJ_EINVAL;
    push_off();
    int csr = csr_of[mycpu()->id][event];
    *value = read_counter(csr);
    pop_off();
    return csr ? 0 : -ZJ_ENOSYS;
}
