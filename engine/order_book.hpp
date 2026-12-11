// A price-time priority limit order book for one instrument.
//
// All memory is allocated by the constructor and none afterwards. One array slot per
// tick in the day's price band, a doubly linked queue of orders per slot, a bitmap to
// find the next non-empty price, and an open-addressed table from order id to order.
// Every operation is O(1) apart from the trades it causes.
//
// Freestanding: no standard library, no exceptions, no clock. The same file builds for
// Linux and for Zero-Jitter. Every command produces at least one event.
#pragma once
#include "types.hpp"

namespace me {

// A set of small integers with fast "next member at or above / at or below", as three
// levels of 64-bit words: up to 262,144 price levels.
class LevelSet {
public:
    explicit LevelSet(uint32_t n) : w0_(new uint64_t[(n + 63) / 64]()), w1_(new uint64_t[64]()) {}
    void add(uint32_t i) { w0_[i >> 6] |= bit(i); w1_[i >> 12] |= bit(i >> 6); w2_ |= bit(i >> 12); }
    void remove(uint32_t i)
    {
        if (w0_[i >> 6] &= ~bit(i)) return;
        if (w1_[i >> 12] &= ~bit(i >> 6)) return;
        w2_ &= ~bit(i >> 12);
    }
    int32_t at_or_above(uint32_t i) const
    {
        if (uint64_t m = w0_[i >> 6] & (~0ULL << (i & 63))) return int32_t((i & ~63u) | lowest(m));
        uint32_t j = i >> 6;
        if (uint64_t m = w1_[j >> 6] & above(j & 63)) { j = (j & ~63u) | lowest(m); return int32_t(j << 6 | lowest(w0_[j])); }
        if (uint64_t m = w2_ & above(j >> 6)) { j = lowest(m); j = j << 6 | lowest(w1_[j]); return int32_t(j << 6 | lowest(w0_[j])); }
        return -1;
    }
    int32_t at_or_below(uint32_t i) const
    {
        if (uint64_t m = w0_[i >> 6] & (~0ULL >> (63 - (i & 63)))) return int32_t((i & ~63u) | highest(m));
        uint32_t j = i >> 6;
        if (uint64_t m = w1_[j >> 6] & below(j & 63)) { j = (j & ~63u) | highest(m); return int32_t(j << 6 | highest(w0_[j])); }
        if (uint64_t m = w2_ & below(j >> 6)) { j = highest(m); j = j << 6 | highest(w1_[j]); return int32_t(j << 6 | highest(w0_[j])); }
        return -1;
    }

private:
    static uint64_t bit(uint32_t i) { return 1ULL << (i & 63); }
    static uint64_t above(uint32_t b) { return b == 63 ? 0 : ~0ULL << (b + 1); }
    static uint64_t below(uint32_t b) { return (1ULL << b) - 1; }
    static uint32_t lowest(uint64_t m) { return uint32_t(__builtin_ctzll(m)); }
    static uint32_t highest(uint64_t m) { return 63u - uint32_t(__builtin_clzll(m)); }
    uint64_t *w0_, *w1_, w2_ = 0;
};

class OrderBook {
public:
    struct Config {
        int64_t tick_paise = 5;
        int64_t band_low = 80000, band_high = 120000;       // the day's price band
        uint32_t max_orders = 1u << 20;                     // resting at once; a power of two
    };

    explicit OrderBook(const Config &c)
        : cfg_(c), nlevels_(uint32_t((c.band_high - c.band_low) / c.tick_paise) + 1), mask_(c.max_orders * 2 - 1),
          shift_(64 - uint32_t(__builtin_ctz(c.max_orders * 2))), levels_(new Level[nlevels_]), nodes_(new Node[c.max_orders]),
          table_(new Slot[c.max_orders * 2]), bids_(nlevels_), asks_(nlevels_)
    {
        for (uint32_t i = 0; i < c.max_orders; i++) nodes_[i].next = i + 1 < c.max_orders ? i + 1 : kNone;
    }
    OrderBook(const OrderBook &) = delete;
    OrderBook &operator=(const OrderBook &) = delete;

    template <class Sink> void apply(const Command &c, Sink &&out)
    {
        switch (c.action) {
        case Action::New:    submit(c, out); break;
        case Action::Cancel: cancel(c.id, out); break;
        case Action::Modify: modify(c, out); break;
        }
    }

    template <class Sink> void submit(const Command &o, Sink &&out)
    {
        Reason r = check(o);
        if (r == Reason::None && find(o.id) != kNone) r = Reason::DuplicateId;
        if (r != Reason::None) { emit(out, EventKind::Rejected, o.id, 0, o.price_paise, o.qty, o.side, r); return; }
        match_and_rest(o, out);
    }

    template <class Sink> void cancel(uint64_t id, Sink &&out)
    {
        uint32_t n = find(id);
        if (n == kNone) { emit(out, EventKind::Rejected, id, 0, 0, 0, Side::Buy, Reason::UnknownId); return; }
        Node &o = nodes_[n];
        emit(out, EventKind::Cancelled, id, 0, price_of(o.level), o.qty, o.side, Reason::None);
        remove(n);
    }

    // Asking for less at the same price keeps the order's place in the queue. Anything
    // else is a new order in all but name, and goes to the back.
    template <class Sink> void modify(const Command &o, Sink &&out)
    {
        uint32_t n = find(o.id);
        if (n == kNone) { emit(out, EventKind::Rejected, o.id, 0, o.price_paise, o.qty, o.side, Reason::UnknownId); return; }
        Command c = o;
        c.side = nodes_[n].side;
        c.type = OrderType::Limit;
        if (Reason r = check(c); r != Reason::None) { emit(out, EventKind::Rejected, c.id, 0, c.price_paise, c.qty, c.side, r); return; }
        emit(out, EventKind::Modified, c.id, 0, c.price_paise, c.qty, c.side, Reason::None);
        if (level_of(c.price_paise) == nodes_[n].level && c.qty <= nodes_[n].qty) {
            levels_[nodes_[n].level].qty -= nodes_[n].qty - c.qty;
            nodes_[n].qty = c.qty;
            return;
        }
        remove(n);
        match_and_rest(c, out);
    }

    // Best prices in paise, or -1 if that side is empty.
    int64_t best_bid() const { return best_bid_ < 0 ? -1 : price_of(uint32_t(best_bid_)); }
    int64_t best_ask() const { return best_ask_ < 0 ? -1 : price_of(uint32_t(best_ask_)); }
    int64_t qty_at(int64_t price) const { return levels_[level_of(price)].qty; }
    uint32_t resting() const { return live_; }
    uint32_t peak_resting() const { return peak_; }
    uint64_t events() const { return seq_; }

    // A hash of the whole book: every order, in priority order. Two books with the same
    // digest will answer every future command identically.
    uint64_t digest() const
    {
        uint64_t h = 1469598103934665603ULL;
        auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ULL; h ^= h >> 29; };
        for (uint32_t l = 0; l < nlevels_; l++)
            for (uint32_t n = levels_[l].head; n != kNone; n = nodes_[n].next) {
                mix(l); mix(nodes_[n].id); mix(uint64_t(nodes_[n].qty)); mix(uint64_t(nodes_[n].side));
            }
        mix(seq_);
        return h;
    }

private:
    static constexpr uint32_t kNone = ~0u;
    struct Level { uint32_t head = kNone, tail = kNone; int64_t qty = 0; };
    struct Node  { uint64_t id = 0; int64_t qty = 0; uint32_t next = kNone, prev = kNone, level = 0; Side side{}; };
    struct Slot  { uint64_t id = 0; uint32_t node = kNone; };

    uint32_t level_of(int64_t p) const { return uint32_t((p - cfg_.band_low) / cfg_.tick_paise); }
    int64_t price_of(uint32_t l) const { return cfg_.band_low + int64_t(l) * cfg_.tick_paise; }

    Reason check(const Command &o) const
    {
        if (o.qty <= 0) return Reason::BadQty;
        if (o.type == OrderType::Market) return Reason::None;
        if (o.price_paise < cfg_.band_low || o.price_paise > cfg_.band_high) return Reason::OutOfBand;
        if ((o.price_paise - cfg_.band_low) % cfg_.tick_paise) return Reason::BadTick;
        return Reason::None;
    }

    template <class Sink>
    void emit(Sink &out, EventKind k, uint64_t id, uint64_t maker, int64_t price, int64_t qty, Side s, Reason r)
    {
        Event e;
        e.seq = ++seq_; e.order_id = id; e.maker_id = maker; e.price_paise = price; e.qty = qty;
        e.kind = k; e.side = s; e.reason = r;
        out(e);
    }

    template <class Sink> void match_and_rest(const Command &o, Sink &out)
    {
        const bool buy = o.side == Side::Buy, market = o.type == OrderType::Market;
        const int32_t limit = market ? (buy ? int32_t(nlevels_) : -1) : int32_t(level_of(o.price_paise));
        int64_t left = o.qty;
        for (;;) {
            const int32_t best = buy ? best_ask_ : best_bid_;
            if (!left || best < 0 || (buy ? best > limit : best < limit)) break;
            const uint32_t n = levels_[best].head;          // best price first, then earliest arrival
            Node &maker = nodes_[n];
            const int64_t q = left < maker.qty ? left : maker.qty;
            left -= q;
            maker.qty -= q;
            levels_[best].qty -= q;
            emit(out, EventKind::Trade, o.id, maker.id, price_of(uint32_t(best)), q, o.side, Reason::None);
            if (!maker.qty) remove(n);
        }
        if (!left) return;
        if (market) { emit(out, EventKind::Cancelled, o.id, 0, 0, left, o.side, Reason::Unfilled); return; }
        if (free_ == kNone) { emit(out, EventKind::Rejected, o.id, 0, o.price_paise, left, o.side, Reason::BookFull); return; }
        rest(o.id, uint32_t(limit), left, o.side);
        emit(out, EventKind::Accepted, o.id, 0, o.price_paise, left, o.side, Reason::None);
    }

    void rest(uint64_t id, uint32_t l, int64_t qty, Side side)
    {
        const uint32_t n = free_;
        Node &o = nodes_[n];
        free_ = o.next;
        o = Node{ id, qty, kNone, levels_[l].tail, l, side };
        Level &lv = levels_[l];
        if (lv.tail == kNone) {
            lv.head = n;
            (side == Side::Buy ? bids_ : asks_).add(l);
            if (side == Side::Buy) { if (int32_t(l) > best_bid_) best_bid_ = int32_t(l); }
            else if (best_ask_ < 0 || int32_t(l) < best_ask_) best_ask_ = int32_t(l);
        } else {
            nodes_[lv.tail].next = n;
        }
        lv.tail = n;
        lv.qty += qty;
        insert(id, n);
        if (++live_ > peak_) peak_ = live_;
    }

    void remove(uint32_t n)
    {
        Node &o = nodes_[n];
        Level &lv = levels_[o.level];
        (o.prev == kNone ? lv.head : nodes_[o.prev].next) = o.next;
        (o.next == kNone ? lv.tail : nodes_[o.next].prev) = o.prev;
        lv.qty -= o.qty;
        if (lv.head == kNone) {
            if (o.side == Side::Buy) { bids_.remove(o.level); if (best_bid_ == int32_t(o.level)) best_bid_ = bids_.at_or_below(o.level); }
            else { asks_.remove(o.level); if (best_ask_ == int32_t(o.level)) best_ask_ = asks_.at_or_above(o.level); }
        }
        erase(o.id);
        o.next = free_;
        free_ = n;
        live_--;
    }

    // Linear probing. The table is never more than half full, and deletion shifts later
    // entries back instead of leaving tombstones, so probe lengths do not creep up over
    // a long day - a source of tail latency that would be the engine's own fault.
    uint32_t home(uint64_t id) const { return uint32_t((id * 0x9E3779B97F4A7C15ULL) >> shift_); }
    uint32_t find(uint64_t id) const
    {
        for (uint32_t i = home(id);; i = (i + 1) & mask_) {
            if (table_[i].node == kNone) return kNone;
            if (table_[i].id == id) return table_[i].node;
        }
    }
    void insert(uint64_t id, uint32_t n)
    {
        uint32_t i = home(id);
        while (table_[i].node != kNone) i = (i + 1) & mask_;
        table_[i].id = id;
        table_[i].node = n;
    }
    void erase(uint64_t id)
    {
        uint32_t i = home(id);
        while (table_[i].id != id || table_[i].node == kNone) i = (i + 1) & mask_;
        for (uint32_t j = i;;) {
            j = (j + 1) & mask_;
            if (table_[j].node == kNone) break;
            const uint32_t h = home(table_[j].id);
            if (((j - h) & mask_) >= ((j - i) & mask_)) { table_[i] = table_[j]; i = j; }    // may move back to i
        }
        table_[i].node = kNone;
    }

    const Config cfg_;
    const uint32_t nlevels_, mask_, shift_;
    Level *const levels_;
    Node *const nodes_;
    Slot *const table_;
    LevelSet bids_, asks_;
    int32_t best_bid_ = -1, best_ask_ = -1;
    uint32_t free_ = 0, live_ = 0, peak_ = 0;
    uint64_t seq_ = 0;
};

}  // namespace me
