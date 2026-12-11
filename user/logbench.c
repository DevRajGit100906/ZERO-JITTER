/* Group commit: the same records, with more and more of them sharing each commit's two
 * flushes. Throughput rises and so does how long the first record in a batch waits. */
#include "ulib.h"

int main(void)
{
    static char rec[64]; static uint32_t lat[2048];
    struct zj_olog_info i;
    if (olog_info(&i) || !i.capacity_bytes) die("logbench: no log partition\n");
    printf("64-byte records\n%7s %10s %12s %12s %12s\n", "batch", "commits", "records/s", "p50 us", "p99 us");
    for (int batch = 1; batch <= 1024; batch *= 4) {
        int commits = batch < 64 ? 300 : 60;
        uint64_t t0 = now_us();
        for (int c = 0; c < commits; c++) {
            uint64_t t = now_us();
            for (int r = 0; r < batch; r++) if (olog_append(1, rec, sizeof rec)) die("logbench: log full\n");
            if (olog_commit()) die("logbench: commit failed\n");
            lat[c] = (uint32_t)(now_us() - t);
        }
        uint64_t us = now_us() - t0;
        sort_u32(lat, (size_t)commits);
        printf("%7d %10d %12lu %12u %12u\n", batch, commits, (uint64_t)commits * (uint64_t)batch * 1000000 / (us ? us : 1),
               lat[commits / 2], lat[commits * 99 / 100]);
    }
    return 0;
}
