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
#include <Workers/multinode/registry.hpp>
#include <Workers/multinode/factory.hpp>
#include <Workers/multinode/options.hpp>

using namespace Workers::Multinode;

namespace {
struct DummyOptions { int v = 0; };

class DummyConnector : public Connector {
public:
  explicit DummyConnector(int v) : v_(v) {}
  void start(MessageHandler) override {}
  void stop() override {}
  void publish(Workers::Queue::Message) override {}
  std::string id() const override { return "dummy"; }
  int v_ = 0;
};

class DummyFactory : public ConnectorFactory<DummyOptions> {
public:
  ConnectorPtr create(const DummyOptions& opt) noexcept override {
    return std::make_unique<DummyConnector>(opt.v);
  }
  std::string scheme() const override { return "dummy"; }
};
} // namespace

class RegistrySuite {
public:

  void create_unknown_returns_null() {
    Registry r;
    DummyOptions o{.v=1};
    auto c = r.create("missing", o);
    REQUIRE(c == nullptr);
  }

  void register_and_create() {
    Registry r;
    r.add<DummyOptions>(std::make_unique<DummyFactory>());

    DummyOptions o{.v=7};
    auto c = r.create("dummy", o);
    REQUIRE(c != nullptr);
    REQUIRE(c->id() == "dummy");
  }
};


TEST_CASE_METHOD(RegistrySuite, "RegistrySuite::create_unknown_returns_null", "[workers][legacy-migrated]") { create_unknown_returns_null(); }
TEST_CASE_METHOD(RegistrySuite, "RegistrySuite::register_and_create", "[workers][legacy-migrated]") { register_and_create(); }
