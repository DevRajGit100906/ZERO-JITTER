// The matching engine on Zero-Jitter. One thread on hart 0 generates orders, writes the
// log and drains events; one thread, alone on an isolated hart, runs the book.
//
//   engine [n=1000000] [rate=0] [cpu=1] [log=0|1] [lat=1000000] [pages=2m|4k] [pin=1|0] [label=zj]
//   engine rebuild      replay the order log into a fresh book and check it; the log must hold
//                       one run with seed 1, so start from a fresh disk (rm build/disk.img; make)
//
// rate is orders per second; 0 means as fast as possible, which measures throughput (the
// latencies are then mostly time spent queueing).
#include "bench.hpp"
#include "cxxrt.hpp"
#include "ulib.h"

using namespace me;

static struct Constructed { uint64_t at; Constructed() : at(rdtime() | 1) {} } constructed;     // proves .init_array ran

static const char *option(int argc, char **argv, const char *key, const char *dflt)
{
    size_t k = strlen(key);
    for (int i = 1; i < argc; i++) if (!strncmp(argv[i], key, k) && argv[i][k] == '=') return argv[i] + k + 1;
    return dflt;
}
static uint64_t number(int argc, char **argv, const char *key, uint64_t dflt)
{
    const char *s = option(argc, argv, key, nullptr);
    return s ? uint64_t(atoi(s)) : dflt;
}

// CRC32C of the event stream, for comparing with the Linux build without moving files.
static uint32_t crc_table[256];
static void crc_init()
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0x82F63B78 : c >> 1;
        crc_table[i] = c;
    }
}
static uint32_t crc(uint32_t c, const void *p, size_t n)
{
    const unsigned char *b = static_cast<const unsigned char *>(p);
    for (c = ~c; n--; b++) c = crc_table[(c ^ *b) & 0xff] ^ (c >> 8);
    return ~c;
}

static Shared *shared;
static OrderBook *book;
static int engine_cpu;
static void engine_thread(void *)
{
    if (affinity(1u << engine_cpu)) die("engine: no cpu %d\n", engine_cpu);
    engine_loop(*shared, *book);
}

// ---------- attribution: why was each slow order slow? ----------
// Walk the orders in sequence. Each one's own share of the engine's time runs from its
// arrival, or from the end of the order before it if that was still in progress, to its
// last event. These windows never overlap, so a trap is charged to exactly one order, and
// only if it took at least half of that window: ticks come every millisecond, and merely
// being nearby is no evidence. An order that mostly waited behind another inherits the
// other's cause, since that is what it was really waiting for.
//
// What no trap explains is counted, not hidden, in two kinds:
//   unexplained-pickup    the engine was idle and polling, yet did not see the order
//   unexplained-service   it was slow while handling the order
// On a board these are cache and TLB misses, or the firmware. Under QEMU they are the host.
static void attribute(const char *label, const Shared &s, const uint32_t *sorted_lat, uint64_t n)
{
    static zj_trace tr[65536];
    enum { TIMER, IPI, DEVICE, FAULT, ECALL, OTHER, PICKUP, SERVICE, NCAUSE };
    static const char *const name[] = { "timer", "ipi", "device", "page-fault", "ecall", "other-trap", "unexplained-pickup", "unexplained-service" };
    uint64_t count[NCAUSE] = {}, slow = 0;
    const int nt = trace_read(engine_cpu, tr, sizeof tr / sizeof tr[0]);
    const uint32_t cut = sorted_lat[n - n / 1000 - 1];
    int k = 0, why = PICKUP;
    for (uint64_t i = 0; i < n; i++) {
        const uint64_t arrived = s.pub[i] - s.lat[i], end = s.pub[i];
        const bool behind = i && s.pub[i - 1] > arrived;
        const uint64_t from = behind ? s.pub[i - 1] : arrived, own = end - from;
        uint64_t cost[NCAUSE] = {};
        while (k < nt && tr[k].cycle < from) k++;
        for (; k < nt && tr[k].cycle < end; k++) {
            const uint16_t c = tr[k].cause;
            cost[c == (ZJ_TRACE_INTR | 5) ? TIMER : c == (ZJ_TRACE_INTR | 1) ? IPI : c == (ZJ_TRACE_INTR | 9) ? DEVICE
                 : c == 8 ? ECALL : c >= 12 && c <= 15 ? FAULT : OTHER] += tr[k].duration;
        }
        if (!behind || own * 2 >= s.lat[i]) {               // its own doing; otherwise keep the last order's cause
            why = uint64_t(s.svc[i]) * 2 >= own ? SERVICE : PICKUP;
            for (int c = TIMER; c <= OTHER; c++) if (cost[c] * 2 >= own) why = c;
        }
        if (s.lat[i] > cut) { slow++; count[why]++; }
    }
    printf("attribution of the %lu samples above p99.9 (%u cycles):\n", slow, cut);
    for (int c = 0; c < NCAUSE; c++) if (count[c]) printf("ATTRIB %s %s %lu\n", label, name[c], count[c]);
}

// ---------- the normal run ----------
static int run(int argc, char **argv)
{
    const uint64_t n = number(argc, argv, "n", 1000000), rate = number(argc, argv, "rate", 0);
    const uint64_t nlat = number(argc, argv, "lat", n < 1000000 ? n : 1000000), seed = number(argc, argv, "seed", 1);
    const bool log = number(argc, argv, "log", 0), pinned = number(argc, argv, "pin", 1);
    const char *label = option(argc, argv, "label", "zj");
    const int huge = strcmp(option(argc, argv, "pages", "2m"), "4k") ? ZJ_MAP_HUGE : 0;
    engine_cpu = int(number(argc, argv, "cpu", 1));
    const OrderBook::Config cfg;

    const size_t size = (size_t(120) << 20) + nlat * 24;
    void *mem = mmap(size, huge);
    if (!mem) die("engine: not enough memory\n");
    zj_arena_init(mem, size);
    shared = new Shared;
    book = new OrderBook(cfg);
    shared->total = n;
    shared->nlat = nlat < n ? nlat : n;
    shared->lat = new uint32_t[nlat]; shared->svc = new uint32_t[nlat]; shared->pub = new uint64_t[nlat];
    uint32_t *a = new uint32_t[nlat], *b = new uint32_t[nlat], *tmp = new uint32_t[nlat];
    Stream *stream = new Stream(seed, cfg);
    zj_arena_seal();

    if (affinity(1)) die("engine: cannot run on hart 0\n");
    const int tid = thread(engine_thread, nullptr, 65536);
    if (tid < 0) die("engine: no thread\n");
    while (!__atomic_load_n(&shared->engine_ready, __ATOMIC_ACQUIRE)) sleep_ms(1);
    if (pinned && pin(nullptr, 0)) die("engine: cannot pin memory\n");
    sleep_ms(20);
    calibrate(*shared);

    // Cycles per second, measured against the timebase, to turn rate into a gap.
    uint64_t c0 = cycles(), t0 = rdtime();
    while (rdtime() - t0 < timebase() / 50) spin_pause();
    const uint64_t hz = (cycles() - c0) * 50;
    const uint64_t gap = rate ? hz / rate : 0;

    zj_hartstat before, after;
    uint64_t nevents = 0, appends = 0;
    uint32_t ecrc = 0;
    hartstat(engine_cpu, &before);
    const uint64_t start = now_us();
    produce(*shared, *stream, gap,
        [&](const Command *c, uint32_t k) {
            if (log && olog_append(ZJ_REC_ORDERS, c, k * sizeof *c)) die("engine: order log full\n");
        },
        [&](const Event *e, uint32_t k) {
            nevents += k;
            ecrc = crc(ecrc, e, k * sizeof *e);
            if (!log) return;
            if (olog_append(ZJ_REC_EVENTS, e, k * sizeof *e)) die("engine: order log full\n");
            if (++appends % 32 == 0 && olog_commit()) die("engine: commit failed\n");
        });
    const uint64_t us = now_us() - start;
    hartstat(engine_cpu, &after);
    __atomic_store_n(&shared->stop, 1u, __ATOMIC_RELEASE);

    if (log) {
        const uint64_t rec[4] = { n, shared->digest, seed, shared->resting };
        if (olog_append(ZJ_REC_DIGEST, rec, sizeof rec) || olog_commit()) die("engine: commit failed\n");
    }
    printf("engine: %lu orders, %lu events in %lu ms (%lu orders/s), %u resting (peak %u)\n", n, nevents, us / 1000,
           n * 1000000 / (us ? us : 1), shared->resting, shared->peak);
    printf("ENGINE label=%s n=%lu seed=%lu events=%lu event_crc=%08x digest=%016lx\n", label, n, seed, nevents, ecrc, shared->digest);
    const uint64_t traps = after.traps - before.traps;
    printf("TRAPS label=%s cpu=%d isolated=%u traps=%lu timer=%lu ipi=%lu device=%lu fault=%lu ecall=%lu shootdowns=%lu allocs=%lu ring_full=%lu\n",
           label, engine_cpu, after.isolated, traps, after.timer - before.timer, after.ipi - before.ipi, after.external - before.external,
           after.faults - before.faults, after.ecalls - before.ecalls, after.shootdowns - before.shootdowns, zj_allocs_after_seal, shared->ring_full);

    if (const uint64_t m = shared->nlat) {
        printf("clock: %lu MHz, harts differ by %ld cycles, round trip %lu\n", hz / 1000000, shared->clock_offset, shared->clock_rtt);
        memcpy(a, shared->lat, m * 4); memcpy(b, shared->svc, m * 4);
        sort(a, m, tmp); sort(b, m, tmp);
        report(label, "latency", a, m, printf);
        report(label, "service", b, m, printf);
        if (m >= 1000) attribute(label, *shared, a, m);
    }
    return 0;
}

// ---------- recovery: is the book rebuilt from the log the book we had? ----------
static int rebuild()
{
    const OrderBook::Config cfg;
    const size_t size = size_t(240) << 20;                  // two books and the pending events
    void *mem = mmap(size, ZJ_MAP_HUGE);
    if (!mem) die("rebuild: not enough memory\n");
    zj_arena_init(mem, size);
    OrderBook *live = new OrderBook(cfg), *again = new OrderBook(cfg);
    Stream *stream = nullptr;
    constexpr uint32_t kPending = 1u << 20;
    Event *pending = new Event[kPending];                   // produced by replay, not yet matched with the log
    uint64_t made = 0, checked = 0, orders = 0, cursor = 0;
    static char buf[ZJ_REC_MAX];
    zj_olog_rec r;
    uint64_t want_digest = 0, want_orders = 0;
    int e;
    while ((e = olog_read(&cursor, &r, buf, sizeof buf)) == 1) {
        if (r.type == ZJ_REC_ORDERS) {
            const Command *c = reinterpret_cast<const Command *>(buf);
            for (uint32_t i = 0; i < r.len / sizeof *c; i++, orders++) {
                live->apply(c[i], [&](const Event &ev) {
                    if (made - checked == kPending) die("REBUILD BAD: events missing from the log\n");
                    pending[made++ % kPending] = ev;
                });
                if (!stream) stream = new Stream(1, cfg);
                const Command sent = stream->next();        // a crash may lose the end, never change the middle
                if (memcmp(&sent, &c[i], sizeof sent)) die("REBUILD BAD: order %lu is not the one that was sent (the log must hold one run, seed 1, from a fresh disk)\n", orders);
                again->apply(sent, [](const Event &) {});
            }
        } else if (r.type == ZJ_REC_EVENTS) {
            const Event *ev = reinterpret_cast<const Event *>(buf);
            for (uint32_t i = 0; i < r.len / sizeof *ev; i++, checked++)
                if (checked == made || memcmp(&pending[checked % kPending], &ev[i], sizeof *ev))
                    die("REBUILD BAD: event %lu differs from the replay\n", checked);
        } else if (r.type == ZJ_REC_DIGEST) {
            memcpy(&want_orders, buf, 8);
            memcpy(&want_digest, buf + 8, 8);
        }
    }
    if (e < 0) die("REBUILD BAD: log read error %d\n", e);
    if (live->digest() != again->digest()) die("REBUILD BAD: digests differ\n");
    if (want_digest && (want_orders != orders || want_digest != live->digest())) die("REBUILD BAD: not the book that was live at shutdown\n");
    printf("REBUILD OK orders=%lu events_checked=%lu resting=%u digest=%016lx clean_shutdown=%d\n", orders, checked,
           live->resting(), live->digest(), want_digest != 0);
    return 0;
}

extern "C" int main(int argc, char **argv)
{
    if (!constructed.at) die("engine: constructors did not run\n");
    crc_init();
    return argc > 1 && !strcmp(argv[1], "rebuild") ? rebuild() : run(argc, argv);
}
