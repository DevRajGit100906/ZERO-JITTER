// A single-producer single-consumer ring: the only thing the two harts share in steady
// state. No locks, no system calls. The producer alone writes tail_ and the consumer
// alone writes head_; they sit on separate cache lines, as do each side's private
// copies of the other's index, so neither invalidates the other's line needlessly.
#pragma once
#include <stdint.h>

namespace me {

template <class T, uint32_t N> class SpscRing {
    static_assert((N & (N - 1)) == 0, "capacity must be a power of two");

public:
    // The slot to fill next, or nullptr when the ring is full. Nothing is visible to
    // the consumer until publish().
    T *claim()
    {
        const uint64_t t = tail_;
        if (t - head_seen_ == N) {
            head_seen_ = __atomic_load_n(&head_, __ATOMIC_ACQUIRE);
            if (t - head_seen_ == N) return nullptr;
        }
        return &slot_[t & (N - 1)];
    }
    // Release: the slot's contents are visible before the index that points at them.
    void publish() { __atomic_store_n(&tail_, tail_ + 1, __ATOMIC_RELEASE); }

    const T *peek()
    {
        const uint64_t h = head_;
        if (h == tail_seen_) {
            tail_seen_ = __atomic_load_n(&tail_, __ATOMIC_ACQUIRE);
            if (h == tail_seen_) return nullptr;
        }
        return &slot_[h & (N - 1)];
    }
    void pop() { __atomic_store_n(&head_, head_ + 1, __ATOMIC_RELEASE); }

private:
    alignas(64) uint64_t tail_ = 0;         // written by the producer
    uint64_t head_seen_ = 0;
    alignas(64) uint64_t head_ = 0;         // written by the consumer
    uint64_t tail_seen_ = 0;
    alignas(64) T slot_[N];
};

}  // namespace me
