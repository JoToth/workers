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

#include "Workers/multinode/connectors.hpp"
#include "Workers/multinode/registry.hpp"
#include "Workers/queue/mpmc_queue.hpp"

#include <atomic>
#include <stop_token>
#include <thread>

namespace Workers::Multinode {

struct InprocLink {
  Queue::BlockingQueue<Queue::Message> a_to_b;
  Queue::BlockingQueue<Queue::Message> b_to_a;
};

class InprocConnector final : public Connector {
public:
  InprocConnector(std::shared_ptr<InprocLink> link, int endpoint, std::string id)
      : link_(std::move(link)), endpoint_(endpoint), id_(std::move(id)) {}

  ~InprocConnector() override { stop(); }

  void start(MessageHandler on_msg) override {
    if (rx_.joinable()) stop();
    handler_ = std::move(on_msg);
    running_.store(true, std::memory_order_release);
    rx_ = std::jthread([this](std::stop_token st) { rx_loop(st); });
  }

  void stop() override {
    running_.store(false, std::memory_order_release);
    handler_ = {};
    if (rx_.joinable()) rx_.request_stop();
    if (link_) {
      link_->a_to_b.close();
      link_->b_to_a.close();
    }
  }

  void publish(Queue::Message msg) override {
    if (endpoint_ == 0) link_->a_to_b.push(std::move(msg));
    else link_->b_to_a.push(std::move(msg));
  }

  std::string id() const override { return id_; }

private:
  void rx_loop(std::stop_token st) {
    auto& inbox = (endpoint_ == 0) ? link_->b_to_a : link_->a_to_b;
    while (!st.stop_requested() && running_.load(std::memory_order_acquire)) {
      Queue::Message m;
      const auto pop_result = inbox.pop(st, m);
      if (pop_result != Queue::PopResult::ok) break;
      if (handler_) handler_(m);
    }
  }

  std::shared_ptr<InprocLink> link_;
  int endpoint_ = 0;
  std::string id_;
  std::atomic<bool> running_{false};
  MessageHandler handler_;
  std::jthread rx_;
};

InprocLinkPtr make_inproc_link() {
  return std::make_shared<InprocLink>();
}

ConnectorPtr make_inproc(InprocLinkPtr link, const InprocOptions& opt) noexcept {
  if (!link) return nullptr;
  if (opt.endpoint != 0 && opt.endpoint != 1) return nullptr;
  return std::make_unique<InprocConnector>(std::move(link), opt.endpoint, opt.id);
}


// ---- Built-in factory registrations ----

class InprocFactory final : public ConnectorFactory<InprocOptions> {
public:
  std::string scheme() const override { return "inproc"; }
  ConnectorPtr create(const InprocOptions& opt) noexcept override {
    // Inproc factory needs a link; this simple factory can't conjure one.
    // So it returns nullptr by design.
    // Use make_inproc_link()+make_inproc() directly, or create a custom factory that
    // owns/shared-passes a link.
    (void)opt;
    return nullptr;
  }
};

// register_builtin_connectors: registers factories that can be created purely from options.
// Inproc is special because it needs a shared link, so we don't register it by default.
void register_builtin_connectors(Registry& r) {
  // Users can still add their own InprocFactory variant that carries a link.
  // TCP / MQTT are registered if compiled in.

#if WORKERS_ENABLE_TCP
  struct TcpFactory final : public ConnectorFactory<TcpOptions> {
    std::string scheme() const override { return "tcp"; }
    ConnectorPtr create(const TcpOptions& opt) noexcept override { return make_tcp(opt); }
  };
  r.add<TcpOptions>(std::make_unique<TcpFactory>());
#endif

#if WORKERS_ENABLE_MQTT
  struct MqttFactory final : public ConnectorFactory<MqttOptions> {
    std::string scheme() const override { return "mqtt"; }
    ConnectorPtr create(const MqttOptions& opt) noexcept override { return make_mqtt(opt); }
  };
  r.add<MqttOptions>(std::make_unique<MqttFactory>());
#endif
}

} // namespace Workers::Multinode
