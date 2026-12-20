/* BSD 3-Clause License
*
* Copyright (c) 2026, Jozsef Toth
* All rights reserved.
*
* Redistribution and use in source and binary forms, with or without
* modification, are permitted provided that the following conditions are met:
*
* 1. Redistributions of source code must retain the above copyright notice,
*    this list of conditions and the following disclaimer.
*
* 2. Redistributions in binary form must reproduce the above copyright notice,
*    this list of conditions and the following disclaimer in the documentation
*    and/or other materials provided with the distribution.
*
* 3. Neither the name of the copyright holder nor the names of its
*    contributors may be used to endorse or promote products derived from
*    this software without specific prior written permission.
*
* THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
* AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
* IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
* ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
* LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
* CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
* SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
* INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
* CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
* ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
* POSSIBILITY OF SUCH DAMAGE.
*/

#pragma once
#include <condition_variable>
#include <algorithm>
#include <deque>
#include <mutex>
#include <atomic>
#include <chrono>
#include <optional>
#include <stop_token>
#include <utility>

namespace Workers::Queue {

enum class PopResult {
  ok,
  closed,
  stopped,
};

/**
 * @brief Blocking multi-producer multi-consumer queue with dynamic storage.
 */
template <class T>
class BlockingQueue {
public:

  /**
   * @brief Push an item and wake one waiting consumer.
   */
  bool push(T v) {
    {
      std::lock_guard lk(m_);
      if (closed_.load(std::memory_order_acquire)) return false;
      q_.push_back(std::move(v));
    }
    cv_.notify_one();
    return true;
  }

  // Stable insertion in an already ordered queue. Comparator is nonblocking,
  // must not reenter the queue, and defines a strict weak ordering.
  template<class Compare>
  bool push_ordered(T v, Compare before) {
    {
      std::lock_guard lk(m_);
      if (closed_.load(std::memory_order_acquire)) return false;
      auto position = std::upper_bound(q_.begin(), q_.end(), v, before);
      q_.insert(position, std::move(v));
    }
    cv_.notify_one();
    return true;
  }

  /**
   * @brief Pop an item, blocking until available or stop is requested.
   */
  PopResult pop(std::stop_token st, T& v) {
    // We cannot rely on stop_token waking std::condition_variable, so we use a timed wait loop.
    std::unique_lock lk(m_);
    while (!st.stop_requested() && !closed_.load(std::memory_order_acquire) && q_.empty()) {
      cv_.wait_for(lk, std::chrono::milliseconds(1));
    }
    if (st.stop_requested()) return PopResult::stopped;
    if (q_.empty()) return PopResult::closed; // invariant: if we reach here with an empty queue and not stopped, the queue must be closed.
    v = std::move(q_.front());
    q_.pop_front();

    return PopResult::ok;
  }

  /**
   * @brief Try to pop without blocking.
   */
  bool try_pop(T& out) {
    return try_pop_if(out, [](const T&) noexcept { return true; });
  }

  // Predicate must be nonblocking and must not reenter this queue.
  template<class Predicate>
  bool try_pop_if(T& out, Predicate&& eligible) {
    std::lock_guard lk(m_);
    if (q_.empty() || !eligible(std::as_const(q_.front()))) return false;
    out = std::move(q_.front());
    q_.pop_front();
    return true;
  }

  /**
   * @brief Wake all waiting consumers.
   */
  void close() {
    {
      std::lock_guard lk(m_);
      closed_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
  }

  void notify_all() { cv_.notify_all(); }

  /**
   * @brief Queue size (approximate under concurrency).
   */
  std::size_t size() const {
    std::lock_guard lk(m_);
    return q_.size();
  }

private:
  mutable std::mutex m_;
  std::condition_variable cv_;
  std::deque<T> q_;
  std::atomic<bool> closed_{false};
};

/**
 * @brief Backwards-compatible alias.
 *
 * Historically the library referred to this blocking MPMC queue as MpmcQueue.
 */
template <class T>
using MpmcQueue = BlockingQueue<T>;

} // namespace Workers::Queue
