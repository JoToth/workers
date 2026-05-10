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
#include <Workers/multinode/connector.hpp>
#include <Workers/multinode/connectors.hpp>
#include <Workers/multinode/options.hpp>

using namespace Workers::Multinode;

class ConnectorAbstractSuite : public Test::Suite {
public:
  ConnectorAbstractSuite() {
    TEST_ADD(ConnectorAbstractSuite::factories_return_nullable);
  }

  void factories_return_nullable() {
#if WORKERS_ENABLE_MULTINODE
    // Inproc should exist when multinode is enabled.
    auto link = make_inproc_link();
    auto c = make_inproc(link, InprocOptions{.id="X"});
    TEST_ASSERT(c != nullptr);
#else
    // All should be null when multinode is ripped out.
    auto link = make_inproc_link();
    auto a = make_inproc(link, InprocOptions{.id="X"});
    TEST_ASSERT(a == nullptr);
#endif

    // TCP and MQTT may be stubbed based on flags.
    auto tcp = make_tcp(TcpOptions{.id="T", .connect_host="127.0.0.1", .connect_port=1});
#if WORKERS_ENABLE_MULTINODE && WORKERS_ENABLE_TCP
    // We don't start it here; just ensure factory exists.
    TEST_ASSERT(tcp != nullptr);
#else
    TEST_ASSERT(tcp == nullptr);
#endif

    auto mqtt = make_mqtt(MqttOptions{.id="M", .broker_uri="tcp://127.0.0.1:1883", .client_id="cid"});
#if WORKERS_ENABLE_MULTINODE && WORKERS_ENABLE_MQTT
    TEST_ASSERT(mqtt != nullptr);
#else
    TEST_ASSERT(mqtt == nullptr);
#endif
  }
};

static ConnectorAbstractSuite suite;
