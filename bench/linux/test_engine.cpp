// Is the engine right? Hand-worked examples, then a million random commands against a
// slow, obvious book built from std::map and std::list. Every event must match.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <random>
#include <unordered_map>
#include <vector>
#include "stream.hpp"

using namespace me;

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

class SlowBook {
public:
    explicit SlowBook(const OrderBook::Config &c) : cfg(c) {}
    std::vector<Event> apply(const Command &c)
    {
        out.clear();
        if (c.action == Action::Cancel) {
            auto it = where.find(c.id);
            if (it == where.end()) add(EventKind::Rejected, c.id, 0, 0, 0, Side::Buy, Reason::UnknownId);
            else { const Resting r = *it->second.pos; add(EventKind::Cancelled, c.id, 0, it->second.price, r.qty, it->second.side, Reason::None); drop(c.id); }
        } else if (c.action == Action::Modify) {
            auto it = where.find(c.id);
            if (it == where.end()) { add(EventKind::Rejected, c.id, 0, c.price_paise, c.qty, c.side, Reason::UnknownId); return out; }
            Command n = c;
            n.side = it->second.side; n.type = OrderType::Limit;
            if (Reason r = check(n); r != Reason::None) { add(EventKind::Rejected, n.id, 0, n.price_paise, n.qty, n.side, r); return out; }
            add(EventKind::Modified, n.id, 0, n.price_paise, n.qty, n.side, Reason::None);
            if (n.price_paise == it->second.price && n.qty <= it->second.pos->qty) { it->second.pos->qty = n.qty; return out; }
            drop(n.id);
            match(n);
        } else {
            Reason r = check(c);
            if (r == Reason::None && where.count(c.id)) r = Reason::DuplicateId;
            if (r != Reason::None) add(EventKind::Rejected, c.id, 0, c.price_paise, c.qty, c.side, r);
            else match(c);
        }
        return out;
    }

private:
    struct Resting { uint64_t id; int64_t qty; };
    using Queue = std::list<Resting>;
    struct Where { Side side; int64_t price; Queue::iterator pos; };
    std::map<int64_t, Queue> bids, asks;
    std::unordered_map<uint64_t, Where> where;
    std::vector<Event> out;
    OrderBook::Config cfg;
    uint64_t seq = 0;

    Reason check(const Command &o) const
    {
        if (o.qty <= 0) return Reason::BadQty;
        if (o.type == OrderType::Market) return Reason::None;
        if (o.price_paise < cfg.band_low || o.price_paise > cfg.band_high) return Reason::OutOfBand;
        return (o.price_paise - cfg.band_low) % cfg.tick_paise ? Reason::BadTick : Reason::None;
    }
    void add(EventKind k, uint64_t id, uint64_t maker, int64_t p, int64_t q, Side s, Reason r)
    {
        Event e;
        e.seq = ++seq; e.order_id = id; e.maker_id = maker; e.price_paise = p; e.qty = q; e.kind = k; e.side = s; e.reason = r;
        out.push_back(e);
    }
    void drop(uint64_t id)
    {
        auto &w = where.at(id);
        auto &side = w.side == Side::Buy ? bids : asks;
        auto lv = side.find(w.price);
        lv->second.erase(w.pos);
        if (lv->second.empty()) side.erase(lv);
        where.erase(id);
    }
    void match(const Command &o)
    {
        const bool buy = o.side == Side::Buy, market = o.type == OrderType::Market;
        auto &opp = buy ? asks : bids;
        int64_t left = o.qty;
        while (left && !opp.empty()) {
            auto lv = buy ? opp.begin() : std::prev(opp.end());
            if (!market && (buy ? lv->first > o.price_paise : lv->first < o.price_paise)) break;
            Resting &m = lv->second.front();
            const int64_t q = std::min(left, m.qty);
            add(EventKind::Trade, o.id, m.id, lv->first, q, o.side, Reason::None);
            left -= q;
            if (!(m.qty -= q)) drop(m.id);
        }
        if (!left) return;
        if (market) { add(EventKind::Cancelled, o.id, 0, 0, left, o.side, Reason::Unfilled); return; }
        if (where.size() == cfg.max_orders) { add(EventKind::Rejected, o.id, 0, o.price_paise, left, o.side, Reason::BookFull); return; }
        Queue &q = (buy ? bids : asks)[o.price_paise];
        q.push_back({ o.id, left });
        where[o.id] = { o.side, o.price_paise, std::prev(q.end()) };
        add(EventKind::Accepted, o.id, 0, o.price_paise, left, o.side, Reason::None);
    }
};

static Command limit(uint64_t id, Side s, int64_t price, int64_t qty) { Command c; c.id = id; c.side = s; c.price_paise = price; c.qty = qty; return c; }
static Command market(uint64_t id, Side s, int64_t qty) { Command c = limit(id, s, 0, qty); c.type = OrderType::Market; return c; }
static Command modify(uint64_t id, int64_t price, int64_t qty) { Command c = limit(id, Side::Buy, price, qty); c.action = Action::Modify; return c; }
static std::vector<Event> go(OrderBook &b, const Command &c) { std::vector<Event> v; b.apply(c, [&](const Event &e) { v.push_back(e); }); return v; }

// The example from the trading-engine plan: best price first, then earliest arrival.
static void worked_example()
{
    OrderBook::Config cfg;
    cfg.band_low = 9000; cfg.band_high = 11000; cfg.max_orders = 1024;
    OrderBook b(cfg);
    enum { Alice = 1, Bob, Carol, Esha, Farah, You };
    go(b, limit(Esha, Side::Buy, 9995, 100));
    go(b, limit(Farah, Side::Buy, 10000, 70));
    go(b, limit(Alice, Side::Sell, 10005, 50));
    go(b, limit(Carol, Side::Sell, 10005, 40));
    go(b, limit(Bob, Side::Sell, 10010, 80));
    const auto e = go(b, limit(You, Side::Buy, 10010, 120));
    CHECK(e.size() == 3);
    CHECK(e[0].maker_id == Alice && e[0].qty == 50 && e[0].price_paise == 10005);
    CHECK(e[1].maker_id == Carol && e[1].qty == 40 && e[1].price_paise == 10005);
    CHECK(e[2].maker_id == Bob && e[2].qty == 30 && e[2].price_paise == 10010);
    CHECK(b.best_bid() == 10000 && b.best_ask() == 10010 && b.qty_at(10010) == 50);
}

static void rules()
{
    OrderBook::Config cfg;
    cfg.band_low = 9000; cfg.band_high = 11000; cfg.max_orders = 4;
    OrderBook b(cfg);
    auto reason = [&](const Command &c) { const auto e = go(b, c); return e.size() == 1 && e[0].kind == EventKind::Rejected ? e[0].reason : Reason::None; };
    CHECK(reason(limit(1, Side::Buy, 9003, 10)) == Reason::BadTick);
    CHECK(reason(limit(1, Side::Buy, 8995, 10)) == Reason::OutOfBand);
    CHECK(reason(limit(1, Side::Buy, 11005, 10)) == Reason::OutOfBand);
    CHECK(reason(limit(1, Side::Buy, 9005, 0)) == Reason::BadQty);
    CHECK(go(b, market(1, Side::Buy, 5))[0].reason == Reason::Unfilled);        // nothing to trade with
    CHECK(go(b, limit(1, Side::Sell, 10000, 10))[0].kind == EventKind::Accepted);
    CHECK(reason(limit(1, Side::Sell, 10000, 10)) == Reason::DuplicateId);
    go(b, limit(2, Side::Sell, 10000, 10));
    go(b, modify(1, 10000, 5));                                                 // less: keeps its place
    CHECK(go(b, market(9, Side::Buy, 1))[0].maker_id == 1);
    go(b, modify(1, 10000, 50));                                                // more: to the back
    CHECK(go(b, market(9, Side::Buy, 1))[0].maker_id == 2);
    Command c = limit(1, Side::Buy, 0, 0);
    c.action = Action::Cancel;
    CHECK(go(b, c)[0].kind == EventKind::Cancelled && reason(c) == Reason::UnknownId);
    for (uint64_t i = 10; i < 13; i++) CHECK(go(b, limit(i, Side::Buy, 9500, 1))[0].kind == EventKind::Accepted);
    CHECK(reason(limit(20, Side::Buy, 9500, 1)) == Reason::BookFull && b.resting() == 4);
}

static void differential(uint64_t seed, int n, uint32_t max_orders, int spread)
{
    OrderBook::Config cfg;
    cfg.band_low = 10000; cfg.band_high = 10000 + 5 * 6000; cfg.max_orders = max_orders;
    OrderBook fast(cfg);
    SlowBook slow(cfg);
    std::mt19937_64 rng(seed);
    auto rnd = [&](int m) { return int(rng() % uint64_t(m)); };
    uint64_t id = 0;
    for (int i = 0; i < n; i++) {
        const int roll = rnd(100);
        Command c;
        c.side = rnd(2) ? Side::Buy : Side::Sell;
        c.qty = rnd(200) ? 1 + rnd(60) : 0;
        c.price_paise = cfg.band_low + 5 * (rnd(50) ? 3000 - spread / 2 + rnd(spread) : rnd(6100)) + (rnd(100) ? 0 : 1);
        const uint64_t old = id ? 1 + (id > 3000 && rnd(4) ? id - uint64_t(rnd(3000)) - 1 : rng() % id) : 1;
        if (roll < 60) c.id = rnd(500) ? ++id : old;
        else if (roll < 68) { c.id = ++id; c.type = OrderType::Market; }
        else if (roll < 88) { c.id = old; c.action = Action::Cancel; }
        else { c.id = old; c.action = Action::Modify; }
        const auto a = go(fast, c), b = slow.apply(c);
        if (a.size() != b.size() || std::memcmp(a.data(), b.data(), a.size() * sizeof(Event))) {
            printf("FAIL seed %lu: command %d gives different events\n", seed, i);
            failures++;
            return;
        }
    }
}

static void determinism()
{
    const OrderBook::Config cfg;
    uint64_t digest[2];
    for (uint64_t &d : digest) {
        OrderBook *b = new OrderBook(cfg);
        Stream s(7, cfg);
        for (int i = 0; i < 200000; i++) b->apply(s.next(), [](const Event &) {});
        d = b->digest();
    }
    CHECK(digest[0] == digest[1]);
}

int main()
{
    worked_example();
    rules();
    for (uint64_t s = 1; s <= 5; s++) differential(s, 200000, s == 5 ? 256 : 1u << 16, s == 3 ? 5000 : 40);
    determinism();
    printf("ENGINE TESTS %s\n", failures ? "FAIL" : "PASS");
    return failures != 0;
}
