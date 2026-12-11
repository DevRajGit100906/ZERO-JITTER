// A deterministic day of orders: 70% limits, 20% cancels, 10% markets around a price
// that wanders. The same seed gives the same stream on every machine.
#pragma once
#include "order_book.hpp"

namespace me {

class Stream {
public:
    Stream(uint64_t seed, const OrderBook::Config &c) : cfg_(c), rng_(seed * 0x9E3779B97F4A7C15ULL + 1), mid_((c.band_low + c.band_high) / 2) {}

    Command next()
    {
        Command c;
        const uint32_t roll = rnd(100);
        ts_ += 1 + rnd(2000);
        c.ts_ns = ts_;
        if (roll >= 70 && roll < 90 && nrecent_) {
            c.action = Action::Cancel;                      // a recent limit, possibly gone by now
            c.id = recent_[rnd(nrecent_ < kRecent ? uint32_t(nrecent_) : kRecent)];
            return c;
        }
        c.id = ++id_;
        c.side = rnd(2) ? Side::Buy : Side::Sell;
        c.qty = 1 + rnd(100);
        if (roll >= 90) { c.type = OrderType::Market; return c; }
        if (rnd(50) == 0) mid_ += (int64_t(rnd(3)) - 1) * cfg_.tick_paise;
        const int64_t margin = 100 * cfg_.tick_paise;
        if (mid_ < cfg_.band_low + margin) mid_ = cfg_.band_low + margin;
        if (mid_ > cfg_.band_high - margin) mid_ = cfg_.band_high - margin;
        const int64_t away = (int64_t(rnd(12) + rnd(12)) - 8) * cfg_.tick_paise;    // mostly passive, some crossing
        c.price_paise = c.side == Side::Buy ? mid_ - away : mid_ + away;
        recent_[nrecent_++ % kRecent] = c.id;
        return c;
    }

private:
    static constexpr uint32_t kRecent = 4096;
    uint32_t rnd(uint32_t n)                                // xorshift64*, reduced without division
    {
        rng_ ^= rng_ >> 12; rng_ ^= rng_ << 25; rng_ ^= rng_ >> 27;
        return uint32_t((((rng_ * 0x2545F4914F6CDD1DULL) >> 32) * n) >> 32);
    }
    OrderBook::Config cfg_;
    uint64_t rng_;
    int64_t mid_, ts_ = 0;
    uint64_t id_ = 0, nrecent_ = 0;
    uint64_t recent_[kRecent] = {};
};

}  // namespace me
