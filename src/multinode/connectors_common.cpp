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
#include <Workers/Workers.hpp>
#include <stdexcept>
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
    struct Receiver {
        std::shared_ptr<InprocLink> link;
        int endpoint;
        std::atomic<bool> running{false};
        Receiver(std::shared_ptr<InprocLink> l, int e) : link(std::move(l)), endpoint(e) {}
    };
public:
    InprocConnector(std::shared_ptr<InprocLink> link, int endpoint, std::string id,
                    std::optional<ThreadOptions> thread = {}, std::optional<PoolHandle> pool = {})
        : receiver_(std::make_shared<Receiver>(std::move(link), endpoint)), id_(std::move(id)),
          options_(std::move(thread)), pool_(std::move(pool)) {}
    ~InprocConnector() override { try { stop(); } catch (...) {} }

    void start(MessageHandler on_msg) override {
        if (rx_.joinable() || managed_) stop();
        receiver_->running.store(true, std::memory_order_release);
        auto body = [state = receiver_, handler = std::move(on_msg)](std::stop_token st) {
            auto& inbox = state->endpoint == 0 ? state->link->b_to_a : state->link->a_to_b;
            while (!st.stop_requested() && state->running.load(std::memory_order_acquire)) {
                Queue::Message m;
                if (inbox.pop(st, m) != Queue::PopResult::ok) break;
                if (!st.stop_requested() && state->running.load(std::memory_order_acquire) && handler) handler(m);
            }
        };
        try {
            if (options_) {
                auto thread = pool_ ? pool_->create_thread(*options_, std::move(body)) : Workers::create_thread(*options_, std::move(body));
                if (!thread) throw std::runtime_error("inproc managed receive thread startup failed");
                managed_.emplace(std::move(thread));
            } else rx_ = std::jthread(std::move(body));
        } catch (...) {
            receiver_->running.store(false, std::memory_order_release);
            throw;
        }
    }
    void stop() override {
        receiver_->running.store(false, std::memory_order_release);
        if (rx_.joinable()) rx_.request_stop();
        receiver_->link->a_to_b.close();
        receiver_->link->b_to_a.close();
        if (rx_.joinable() && rx_.get_id() != std::this_thread::get_id()) rx_.join();
        if (managed_) {
            auto status = managed_->stop();
            if (status) status = managed_->remove();
            if (!status && status.code != ErrorCode::stale_handle)
                throw std::runtime_error("inproc managed receive thread cleanup pending");
            managed_.reset();
        }
    }
    void publish(Queue::Message msg) override {
        if (receiver_->endpoint == 0) receiver_->link->a_to_b.push(std::move(msg));
        else receiver_->link->b_to_a.push(std::move(msg));
    }
    std::string id() const override { return id_; }
private:
    std::shared_ptr<Receiver> receiver_;
    std::string id_;
    std::optional<ThreadOptions> options_;
    std::optional<PoolHandle> pool_;
    std::optional<ThreadHandle> managed_;
    std::jthread rx_;
};

InprocLinkPtr make_inproc_link() {
  return std::make_shared<InprocLink>();
}

ConnectorPtr make_inproc(InprocLinkPtr link, const InprocOptions& opt) noexcept {
  if (!link) return nullptr;
  if (opt.endpoint != 0 && opt.endpoint != 1) return nullptr;
  try { return std::make_unique<InprocConnector>(std::move(link), opt.endpoint, opt.id); }
  catch (...) { return nullptr; }
}


ConnectorPtr make_inproc(InprocLinkPtr link, const InprocOptions& opt, const ThreadOptions& thread) noexcept {
    if (!link || (opt.endpoint != 0 && opt.endpoint != 1)) return nullptr;
    try { return std::make_unique<InprocConnector>(std::move(link), opt.endpoint, opt.id, thread); }
    catch (...) { return nullptr; }
}
ConnectorPtr make_inproc(InprocLinkPtr link, const InprocOptions& opt, const ThreadOptions& thread, const PoolHandle& pool) noexcept {
    if (!link || (opt.endpoint != 0 && opt.endpoint != 1)) return nullptr;
    try { return std::make_unique<InprocConnector>(std::move(link), opt.endpoint, opt.id, thread, pool); }
    catch (...) { return nullptr; }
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
