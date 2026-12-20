#pragma once

#include <atomic>
#include <cstddef>
#include <mutex>

namespace Workers::detail {
// A synchronous callback owns a logical reservation, not the lifecycle
// mutex. All depth accesses use atomic_ref: waiters can sleep without holding
// the gate, and the original object layout is retained. The gate serializes
// final validation, reservation acquisition, and retirement. Nested callbacks
// on the owning thread retain the outer reservation, including on unwind.
class CallbackReservation final {
 public:
    using Lock = std::unique_lock<std::recursive_mutex>;

    static void wait_turn(Lock& lock, std::size_t& depth) {
        std::atomic_ref state(depth);
        while (const auto observed = state.load(std::memory_order_relaxed)) {
            if (owned_here(depth)) return;
            lock.unlock();
            state.wait(observed, std::memory_order_relaxed);
            lock.lock();
        }
    }

    // Retirement from a callback on this object is refused; another thread
    // drains the reservation before mutating lifecycle state.
    static bool drain(Lock& lock, std::size_t& depth) {
        if (owned_here(depth)) return false;
        wait_turn(lock, depth);
        return true;
    }

    CallbackReservation(Lock& lock, std::size_t& depth) noexcept
        : gate_(*lock.mutex()), depth_(depth), previous_(current_) {
        std::atomic_ref(depth_).fetch_add(1, std::memory_order_relaxed);
        current_ = this;
        lock.unlock();
    }

    ~CallbackReservation() {
        std::lock_guard lock(gate_);
        current_ = previous_;
        std::atomic_ref state(depth_);
        if (state.fetch_sub(1, std::memory_order_relaxed) == 1) state.notify_all();
    }

    CallbackReservation(const CallbackReservation&) = delete;
    CallbackReservation& operator=(const CallbackReservation&) = delete;

 private:
    static_assert(alignof(std::size_t) >= std::atomic_ref<std::size_t>::required_alignment);
    static bool owned_here(const std::size_t& depth) noexcept {
        for (auto* entry = current_; entry; entry = entry->previous_) {
            if (&entry->depth_ == &depth) return true;
        }
        return false;
    }
    // Inline TLS is shared by the process archive and core library in the
    // supported combined build; no per-adapter allocation or object ABI change.
    static inline thread_local const CallbackReservation* current_ = nullptr;
    std::recursive_mutex& gate_;
    std::size_t& depth_;
    const CallbackReservation* previous_;
};
} // namespace Workers::detail
