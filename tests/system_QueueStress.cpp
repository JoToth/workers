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
#include <random>
#include <thread>
#include <vector>

#include "test_util.hpp"

using Workers::Queue::MpmcQueue;

class QueueStressSuite {
public:

#if WORKERS_ENABLE_STRESS_TESTS
  void run_for_short_time() {
    // Fixed work makes this repeatable and lets us prove no item was lost.
    // Workers are joined before the queue is destroyed (including on failure).
    constexpr int producers = 8;
    constexpr int consumers = 8;
    constexpr int per_producer = 4000;
    constexpr int total = producers * per_producer;
    MpmcQueue<int> q;
    std::atomic<int> consumed{0};
    std::atomic<long long> sum{0};
    std::atomic<bool> producer_failed{false};
    {
      std::vector<std::jthread> cs;
      for (int i = 0; i < consumers; ++i) {
        cs.emplace_back([&](std::stop_token) {
          int v = 0;
          while (q.pop({}, v) == Workers::Queue::PopResult::ok) {
            sum.fetch_add(v, std::memory_order_relaxed);
            consumed.fetch_add(1, std::memory_order_relaxed);
          }
        });
      }
      {
        std::vector<std::jthread> ps;
        for (int i = 0; i < producers; ++i) {
          ps.emplace_back([&, i](std::stop_token) {
            for (int k = 0; k < per_producer; ++k) {
              if (!q.push(i * per_producer + k)) {
                producer_failed.store(true, std::memory_order_relaxed);
                return;
              }
              if ((k & 255) == 0) std::this_thread::yield();
            }
          });
        }
      } // producers joined; no more writes
      q.close(); // consumers drain everything before observing closed
    } // consumers joined
    REQUIRE_FALSE(producer_failed.load());
    REQUIRE(consumed.load() == total);
    REQUIRE(sum.load() == (static_cast<long long>(total) * (total - 1)) / 2);
    REQUIRE(q.size() == 0);
  }
#endif
};


#if WORKERS_ENABLE_STRESS_TESTS
TEST_CASE_METHOD(QueueStressSuite, "QueueStressSuite::run_for_short_time", "[workers][legacy-migrated]") { run_for_short_time(); }
#endif
