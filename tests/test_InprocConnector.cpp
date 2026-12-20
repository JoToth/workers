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
#include <Workers/queue/message.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>

using namespace std::chrono_literals;

namespace {

bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) return true;
    std::this_thread::yield();
  }
  return pred();
}

} // namespace

#include <vector>
#include <string>
#include <string_view>
#include <cstring>


static std::vector<unsigned char> to_bytes(const char* s) {
  const auto n = std::char_traits<char>::length(s);
  std::vector<unsigned char> out;
  out.reserve(n);
  for (std::size_t i = 0; i < n; ++i) out.push_back(static_cast<unsigned char>(s[i]));
  return out;
}
static bool bytes_equal(const std::vector<unsigned char>& v, const char* s) {
  const auto n = std::char_traits<char>::length(s);
  if (v.size() != n) return false;
  for (std::size_t i = 0; i < n; ++i) {
    if (v[i] != static_cast<unsigned char>(s[i])) return false;
  }
  return true;
}

class InprocConnectorSuite {
public:

  void a_to_b_delivery() {
    auto link = Workers::Multinode::make_inproc_link();

    auto A = Workers::Multinode::make_inproc(link, Workers::Multinode::InprocOptions{.id="A", .endpoint=0});
    auto B = Workers::Multinode::make_inproc(link, Workers::Multinode::InprocOptions{.id="B", .endpoint=1});

    REQUIRE(A != nullptr);
    REQUIRE(B != nullptr);

    std::atomic<bool> got{false};

    B->start([&](const Workers::Queue::Message& m) {
      if (m.topic == "t" && bytes_equal(m.body, "hello")) {
        got.store(true, std::memory_order_release);
      }
    });

    A->start([](const Workers::Queue::Message&) {});
    A->publish(Workers::Queue::Message{.topic="t", .body=to_bytes("hello")});

    REQUIRE(wait_until([&] { return got.load(std::memory_order_acquire); }, 2000ms));

    A->stop();
    B->stop();
  }

  void stop_unblocks() {
    auto link = Workers::Multinode::make_inproc_link();
    auto A = Workers::Multinode::make_inproc(link, Workers::Multinode::InprocOptions{.id="A", .endpoint=0});
    REQUIRE(A != nullptr);

    A->start([](const Workers::Queue::Message&) {});
    A->stop();
    REQUIRE(true);
  }
};


TEST_CASE_METHOD(InprocConnectorSuite, "InprocConnectorSuite::a_to_b_delivery", "[workers][legacy-migrated]") { a_to_b_delivery(); }
TEST_CASE_METHOD(InprocConnectorSuite, "InprocConnectorSuite::stop_unblocks", "[workers][legacy-migrated]") { stop_unblocks(); }
