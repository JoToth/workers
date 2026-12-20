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
#include <Workers/multinode/options.hpp>
#include <Workers/queue/message.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#include "test_util.hpp"

using namespace Workers::Multinode;

#if WORKERS_ENABLE_MULTINODE && WORKERS_ENABLE_TCP

class TcpConnectorSuite {
public:

  void client_to_server_and_back() {
    using namespace std::chrono_literals;

    // Try a handful of ports to avoid collisions.
    ConnectorPtr server;
    ConnectorPtr client;
    std::uint16_t chosen = 0;

    for (std::uint16_t port = 45000; port < 45100; ++port) {
      TcpOptions sopt;
      sopt.id = "server";
      sopt.listen_port = port;

      TcpOptions copt;
      copt.id = "client";
      copt.connect_host = "127.0.0.1";
      copt.connect_port = port;

      server = make_tcp(sopt);
      client = make_tcp(copt);
      if (server && client) { chosen = port; break; }
    }

    REQUIRE(server.get() != nullptr);
    REQUIRE(client.get() != nullptr);
    REQUIRE(chosen != 0);

    std::atomic<int> server_got{0};
    std::atomic<int> client_got{0};

    server->start([&](const Workers::Queue::Message& m){
      if (m.topic == "ping") server_got.fetch_add(1);
    });

    client->start([&](const Workers::Queue::Message& m){
      if (m.topic == "pong") client_got.fetch_add(1);
    });

    // Allow connect/accept to establish.
    std::this_thread::sleep_for(30ms);

    client->publish(Workers::Queue::Message{"ping", {1,2,3}});
    REQUIRE(Workers::TestUtil::wait_until([&]{ return server_got.load() >= 1; }, 1500ms));

    server->publish(Workers::Queue::Message{"pong", {9,8,7}});
    REQUIRE(Workers::TestUtil::wait_until([&]{ return client_got.load() >= 1; }, 1500ms));

    client->stop();
    server->stop();
  }

  void stop_before_start_is_safe() {
    TcpOptions opt;
    opt.id = "x";
    opt.connect_host = "127.0.0.1";
    opt.connect_port = 1; // almost certainly closed

    auto c = make_tcp(opt);
    REQUIRE(c.get() != nullptr);

    // Stop without start should be safe/no-op.
    c->stop();
  }
};

static TcpConnectorSuite tcpConnectorSuite;

#else

// When TCP is compiled out, factory must return nullptr (covered by ConnectorAbstractSuite),
// and no TCP tests are registered.

#endif

TEST_CASE_METHOD(TcpConnectorSuite, "TcpConnectorSuite::client_to_server_and_back", "[workers][legacy-migrated]") { client_to_server_and_back(); }
TEST_CASE_METHOD(TcpConnectorSuite, "TcpConnectorSuite::stop_before_start_is_safe", "[workers][legacy-migrated]") { stop_before_start_is_safe(); }
