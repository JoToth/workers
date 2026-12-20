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

#include <catch2/catch_test_macros.hpp>
#include <Workers/queue/mpmc_queue.hpp>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "test_util.hpp"

using Workers::Queue::MpmcQueue;

class MpmcQueueSuite {
public:

  void fifo_single_thread() {
    MpmcQueue<int> q;
    q.push(1);
    q.push(2);
    q.push(3);

    std::stop_source ss;
    int a = 0;
    int b = 0;
    int c = 0;

    REQUIRE(q.pop(ss.get_token(), a) == Workers::Queue::PopResult::ok);
    REQUIRE(a == 1);
    REQUIRE(q.pop(ss.get_token(), b) == Workers::Queue::PopResult::ok);
    REQUIRE(b == 2);
    REQUIRE(q.pop(ss.get_token(), c) == Workers::Queue::PopResult::ok);
    REQUIRE(c == 3);
  }

  void blocking_pop_wakes() {
    MpmcQueue<int> q;
    std::atomic<int> got{-1};

    std::jthread t([&](std::stop_token st){
      int v = 0;
      if (q.pop(st, v) == Workers::Queue::PopResult::ok) got.store(v, std::memory_order_release);
    });

    // ensure consumer is waiting
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    q.push(42);

    REQUIRE(Workers::TestUtil::wait_until([&]{ return got.load(std::memory_order_acquire) == 42; },
                                              std::chrono::milliseconds(250)));
  }

  void mpmc_exactly_once() {
  constexpr int producers = 4;
  constexpr int consumers = 4;
  constexpr int per_producer = 2000;
  constexpr int total = producers * per_producer;

  MpmcQueue<int> q;

  std::vector<std::atomic<unsigned char>> seen(static_cast<size_t>(total));
  for (auto& x : seen) x.store(0, std::memory_order_relaxed);

  std::atomic<int> remaining{total};
  std::atomic<int> invalid_values{0};
  std::atomic<int> duplicates{0};
  std::stop_source stop;

  // Producers
  std::vector<std::jthread> ps;
  ps.reserve(producers);
  for (int p=0; p<producers; ++p) {
    ps.emplace_back([&, p](std::stop_token){
      const int start = p * per_producer;
      const int end = start + per_producer;
      for (int v=start; v<end; ++v) {
        q.push(v);
      }
    });
  }

  // Consumers
  std::vector<std::jthread> cs;
  cs.reserve(consumers);
  for (int c=0; c<consumers; ++c) {
    cs.emplace_back([&](std::stop_token){
      while (!stop.stop_requested()) {
        int v = 0;
        if (q.pop(stop.get_token(), v) != Workers::Queue::PopResult::ok) break;

        const int idx = v;
        if (idx < 0 || idx >= total) {
          invalid_values.fetch_add(1, std::memory_order_relaxed);
        } else {
          const auto prev = seen[static_cast<size_t>(idx)].exchange(1, std::memory_order_relaxed);
          if (prev != 0) {
            duplicates.fetch_add(1, std::memory_order_relaxed);
          }
        }

        if (remaining.fetch_sub(1, std::memory_order_relaxed) == 1) {
          // last item consumed
          stop.request_stop();
          q.notify_all();
          break;
        }
      }
    });
  }

  // Join producer threads before assessing completion. No Catch2 assertions in worker threads.
  for (auto& t : ps) t.join();

  const bool completed = Workers::TestUtil::wait_until(
      [&]{ return remaining.load(std::memory_order_relaxed) == 0; },
      std::chrono::milliseconds(2000));

  stop.request_stop();
  q.notify_all();
  for (auto& t : cs) t.join();

  REQUIRE(completed);
  REQUIRE(remaining.load(std::memory_order_relaxed) == 0);
  REQUIRE(invalid_values.load(std::memory_order_relaxed) == 0);
  REQUIRE(duplicates.load(std::memory_order_relaxed) == 0);
  for (const auto& item : seen) {
    REQUIRE(item.load(std::memory_order_relaxed) == 1);
  }
}

};


TEST_CASE_METHOD(MpmcQueueSuite, "MpmcQueueSuite::fifo_single_thread", "[workers][legacy-migrated]") { fifo_single_thread(); }
TEST_CASE_METHOD(MpmcQueueSuite, "MpmcQueueSuite::blocking_pop_wakes", "[workers][legacy-migrated]") { blocking_pop_wakes(); }
TEST_CASE_METHOD(MpmcQueueSuite, "MpmcQueueSuite::mpmc_exactly_once", "[workers][legacy-migrated]") { mpmc_exactly_once(); }
