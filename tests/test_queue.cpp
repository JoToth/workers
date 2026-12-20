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
#include <stop_token>
#include <thread>

using namespace Workers::Queue;

class QueueSuite {
public:

  void test_push_pop() {
    MpmcQueue<int> q;

    std::jthread producer([&](std::stop_token st){
      for (int i=0;i<100 && !st.stop_requested();++i) q.push(i);
      q.notify_all();
    });

    std::atomic<int> consumed{0};
    std::jthread consumer([&](std::stop_token st){
      int count = 0;
      while (!st.stop_requested() && count < 100) {
        int v = 0;
        if (q.pop(st, v) != Workers::Queue::PopResult::ok) break;
        ++count;
      }
      consumed.store(count, std::memory_order_relaxed);
    });
    producer.join();
    consumer.join();
    REQUIRE(consumed.load(std::memory_order_relaxed) == 100);
  }
};


TEST_CASE_METHOD(QueueSuite, "QueueSuite::test_push_pop", "[workers][legacy-migrated]") { test_push_pop(); }
