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

#include <cpptest.h>
#include <Workers/queue/mpmc_queue.hpp>

#include <atomic>
#include <chrono>
#include <random>
#include <thread>
#include <vector>

#include "test_util.hpp"

using Workers::Queue::MpmcQueue;

class QueueStressSuite : public Test::Suite {
public:
  QueueStressSuite() {
#if WORKERS_ENABLE_STRESS_TESTS
    TEST_ADD(QueueStressSuite::run_for_short_time);
#endif
  }

#if WORKERS_ENABLE_STRESS_TESTS
  void run_for_short_time() {
    MpmcQueue<int> q;
    std::atomic<bool> running{true};
    std::atomic<int> produced{0}, consumed{0};

    constexpr int producers = 8;
    constexpr int consumers = 8;

    std::vector<std::jthread> ps, cs;
    for (int i=0;i<producers;++i) {
      ps.emplace_back([&](std::stop_token){
        int v = i * 1'000'000;
        while (running.load(std::memory_order_relaxed)) {
          q.push(v++);
          produced.fetch_add(1, std::memory_order_relaxed);
          if ((v & 255) == 0) std::this_thread::yield();
        }
      });
    }

    std::stop_source ss;
    for (int i=0;i<consumers;++i) {
      cs.emplace_back([&](std::stop_token){
        while (running.load(std::memory_order_relaxed) || (consumed.load()<produced.load())) {
          int x = 0;
          if (q.pop(ss.get_token(), x) != Workers::Queue::PopResult::ok) break;
          consumed.fetch_add(1, std::memory_order_relaxed);
        }
      });
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    running.store(false, std::memory_order_relaxed);

    TEST_ASSERT(Workers::TestUtil::wait_until([&]{ return consumed.load() >= produced.load() - 1000; },
                                              std::chrono::milliseconds(1000)));

    ss.request_stop();
    q.notify_all();
  }
#endif
};

static QueueStressSuite suite;
