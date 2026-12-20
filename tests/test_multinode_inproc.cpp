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
#include <Workers/multinode/connectors.hpp>

#include <atomic>
#include <chrono>
#include <thread>

using namespace Workers;

class InprocSuite {
public:

  void test_inproc_roundtrip() {
    auto link = Multinode::make_inproc_link();
    auto a = Multinode::make_inproc(link, Multinode::InprocOptions{.id="A", .endpoint=0});
    auto b = Multinode::make_inproc(link, Multinode::InprocOptions{.id="B", .endpoint=1});

    if (!a || !b) {
      // Multinode compiled out: treat as skipped.
      REQUIRE(true);
      return;
    }

    std::atomic<int> got{0};
    b->start([&](const Queue::Message& m){
      if (m.topic == "x") got.fetch_add(1, std::memory_order_relaxed);
    });
    a->start([](const Queue::Message&){});

    a->publish(Queue::Message{"x", {1}});
    a->publish(Queue::Message{"x", {2}});

    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    a->stop();
    b->stop();

    REQUIRE(got.load(std::memory_order_relaxed) == 2);
  }
};


TEST_CASE_METHOD(InprocSuite, "InprocSuite::test_inproc_roundtrip", "[workers][legacy-migrated]") { test_inproc_roundtrip(); }
