// The measured workload, shared by both builds: the engine's polling loop, the producer
// that feeds it, the clock calibration between their harts, and the report. The platform
// supplies cycles() and a printf.
#pragma once
#include "spsc_ring.hpp"
#include "stream.hpp"

#if defined(__riscv)
#if defined(__linux__) && defined(ZJ_USE_TIME)
// Recent Linux kernels block user-mode rdcycle unless perf_user_access allows it.
static inline uint64_t cycles() { uint64_t v; __asm__ volatile("rdtime %0" : "=r"(v)); return v; }
#else
static inline uint64_t cycles() { uint64_t v; __asm__ volatile("rdcycle %0" : "=r"(v)); return v; }
#endif
static inline void spin_pause() { __asm__ volatile("nop" ::: "memory"); }
#else
static inline uint64_t cycles() { uint32_t a, d; __asm__ volatile("rdtsc" : "=a"(a), "=d"(d)); return uint64_t(d) << 32 | a; }
static inline void spin_pause() { __asm__ volatile("pause" ::: "memory"); }
#endif

namespace me {

struct alignas(64) InSlot { Command cmd; uint64_t enqueued; };
using OrderRing = SpscRing<InSlot, 1u << 14>;
using EventRing = SpscRing<Event, 1u << 16>;

// Everything both harts touch, plus the latency arrays, in one preallocated block.
struct Shared {
    OrderRing orders;
    EventRing events;
    alignas(64) volatile uint64_t ping = 0;
    alignas(64) volatile uint64_t pong = 0;
    alignas(64) volatile uint32_t engine_ready = 0, stop = 0, engine_done = 0;
    uint64_t total = 0;             // commands to expect
    uint64_t nlat = 0;              // how many of them to time
    uint32_t *lat = nullptr;        // enqueue to last event published, on the producer's clock
    uint32_t *svc = nullptr;        // dequeue to last event published: the engine's own work
    uint64_t *pub = nullptr;        // when it was published, on the engine's clock
    int64_t clock_offset = 0;       // engine's clock minus producer's
    uint64_t clock_rtt = 0;
    uint64_t ring_full = 0;         // times the engine had to wait for event space
    uint64_t digest = 0;
    uint32_t resting = 0, peak = 0;
};

static inline uint32_t clamp32(int64_t v) { return v < 0 ? 0 : v > 0xffffffffLL ? 0xffffffffu : uint32_t(v); }

// The engine's hart runs this and nothing else. It polls, never blocks, makes no system
// call and allocates nothing.
static inline void engine_loop(Shared &s, OrderBook &book)
{
    __atomic_store_n(&s.engine_ready, 1u, __ATOMIC_RELEASE);
    for (uint64_t last = 0;;) {                                 // answer clock pings until told to start
        const uint64_t p = __atomic_load_n(&s.ping, __ATOMIC_ACQUIRE);
        if (p == ~0ULL) break;
        if (p != last) { last = p; __atomic_store_n(&s.pong, cycles(), __ATOMIC_RELEASE); }
    }
    for (uint64_t i = 0; i < s.total; i++) {
        const InSlot *in;
        while (!(in = s.orders.peek())) spin_pause();
        const uint64_t start = cycles();
        const uint64_t enqueued = in->enqueued;
        book.apply(in->cmd, [&s](const Event &e) {
            Event *out;
            while (!(out = s.events.claim())) { s.ring_full++; spin_pause(); }
            *out = e;
            s.events.publish();
        });
        const uint64_t end = cycles();
        s.orders.pop();
        if (i < s.nlat) {
            s.lat[i] = clamp32(int64_t(end - enqueued) - s.clock_offset);
            s.svc[i] = clamp32(int64_t(end - start));
            s.pub[i] = end;
        }
    }
    s.digest = book.digest();
    s.resting = book.resting();
    s.peak = book.peak_resting();
    __atomic_store_n(&s.engine_done, 1u, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&s.stop, __ATOMIC_ACQUIRE)) spin_pause();    // exiting would trap; wait to be counted
}

// Cycle counters on different harts need not agree. Bounce timestamps as NTP does and
// believe the fastest round trip; half of it bounds the error.
static inline void calibrate(Shared &s)
{
    uint64_t best = ~0ULL;
    for (uint64_t i = 1; i <= 2000; i++) {
        const uint64_t before = __atomic_load_n(&s.pong, __ATOMIC_ACQUIRE);
        const uint64_t t0 = cycles();
        __atomic_store_n(&s.ping, i, __ATOMIC_RELEASE);
        uint64_t theirs;
        while ((theirs = __atomic_load_n(&s.pong, __ATOMIC_ACQUIRE)) == before) spin_pause();
        const uint64_t t1 = cycles();
        if (t1 - t0 < best) { best = t1 - t0; s.clock_offset = int64_t(theirs - (t0 + (t1 - t0) / 2)); s.clock_rtt = best; }
    }
}

// Feed the engine and collect its events. A chunk of commands goes to on_orders before
// any of it is sent, so a log written there is always ahead of the engine. gap is the
// number of cycles between orders, or 0 to go as fast as the ring allows.
template <class OnOrders, class OnEvents>
static inline void produce(Shared &s, Stream &stream, uint64_t gap, OnOrders &&on_orders, OnEvents &&on_events)
{
    static constexpr uint32_t kChunk = 512, kBatch = 512;
    static Command chunk[kChunk];
    static Event batch[kBatch];
    uint32_t nb = 0;
    auto drain = [&](uint32_t max) {
        for (const Event *e; max && (e = s.events.peek()); max--) {
            batch[nb++] = *e;
            s.events.pop();
            if (nb == kBatch) { on_events(batch, nb); nb = 0; }
        }
    };
    __atomic_store_n(&s.ping, ~0ULL, __ATOMIC_RELEASE);
    uint64_t next = cycles();
    for (uint64_t sent = 0; sent < s.total;) {
        const uint32_t n = uint32_t(s.total - sent < kChunk ? s.total - sent : kChunk);
        for (uint32_t i = 0; i < n; i++) chunk[i] = stream.next();
        on_orders(chunk, n);
        if (gap && next < cycles()) next = cycles();            // a pause for logging is not a backlog to catch up
        for (uint32_t i = 0; i < n; i++) {
            if (gap) { while (cycles() < next) drain(4); next += gap; }
            InSlot *slot;
            while (!(slot = s.orders.claim())) drain(64);
            slot->cmd = chunk[i];
            slot->enqueued = cycles();
            s.orders.publish();
            drain(4);
        }
        sent += n;
    }
    while (!__atomic_load_n(&s.engine_done, __ATOMIC_ACQUIRE)) drain(64);
    drain(~0u);
    if (nb) on_events(batch, nb);
}

static inline void sort(uint32_t *a, uint64_t n, uint32_t *tmp)     // radix, two passes of 16 bits
{
    static uint64_t count[65537];
    for (int pass = 0; pass < 2; pass++) {
        for (uint64_t &c : count) c = 0;
        for (uint64_t i = 0; i < n; i++) count[((a[i] >> (16 * pass)) & 0xffff) + 1]++;
        for (uint32_t i = 0; i < 65536; i++) count[i + 1] += count[i];
        for (uint64_t i = 0; i < n; i++) tmp[count[(a[i] >> (16 * pass)) & 0xffff]++] = a[i];
        uint32_t *t = a; a = tmp; tmp = t;
    }
}

// Percentiles, then the distribution's tail as lines tools/plot_ccdf.py reads:
//   CCDF label metric fraction_above_in_millionths cycles
template <class Printf>
static inline void report(const char *label, const char *metric, const uint32_t *v, uint64_t n, Printf &&print)
{
    auto at = [&](uint64_t num, uint64_t den) { uint64_t i = n - n * num / den; return v[i >= n ? n - 1 : i]; };
    print("LATENCY %s %s n=%lu p50=%u p99=%u p99.9=%u p99.99=%u max=%u\n", label, metric, (unsigned long)n, at(1, 2), at(1, 100),
          at(1, 1000), at(1, 10000), v[n - 1]);
    for (uint64_t above = 1000000; above >= 1; above = above * 3 / 4) {
        if (n * above / 1000000 == 0) break;                        // fewer than one sample up there
        print("CCDF %s %s %lu %u\n", label, metric, (unsigned long)above, at(above, 1000000));
    }
}

}  // namespace me
