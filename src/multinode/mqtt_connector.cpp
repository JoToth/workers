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
#if WORKERS_ENABLE_MULTINODE && WORKERS_ENABLE_MQTT
#include <Workers/Workers.hpp>
#include "mqtt_options.hpp"
#include <mosquitto.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <thread>

namespace Workers::Multinode {
namespace {
using namespace std::chrono_literals;
constexpr std::size_t max_queued_messages = 256;
constexpr std::size_t max_queued_bytes = 16 * 1024 * 1024;
constexpr int keepalive_seconds = 30;
constexpr int poll_ms = 25;

void require_success(int result, const char* operation) {
    if (result != MOSQ_ERR_SUCCESS)
        throw std::runtime_error(std::string("MQTT ") + operation + ": " + mosquitto_strerror(result));
}
// libmosquitto initialization is process-wide and not thread-safe. Do not
// call global cleanup while an application or another connector may use it.
void initialize_library() {
    static const int result = mosquitto_lib_init();
    require_success(result, "library initialization");
}
using Client = std::unique_ptr<mosquitto, decltype(&mosquitto_destroy)>;
struct Session {
    MqttOptions options;
    mqtt_detail::Endpoint endpoint;
    MessageHandler handler;
    Client client{nullptr, &mosquitto_destroy};
    std::atomic<bool> running{true};
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Queue::Message> pending;
    std::size_t pending_bytes = 0;
    // These fields are accessed only by the network-loop thread and its
    // synchronous libmosquitto callbacks.
    bool connected = false;
    bool in_flight = false;
    bool tls_verification_failed = false;
    std::exception_ptr failure;

    Session(MqttOptions opt, mqtt_detail::Endpoint ep, MessageHandler on_msg)
        : options(std::move(opt)), endpoint(std::move(ep)), handler(std::move(on_msg)) {}
    void cancel() noexcept {
        { std::lock_guard lock(mutex); running.store(false); }
        cv.notify_all();
    }
    void enqueue(Queue::Message msg) {
        if (msg.topic.empty() || mqtt_detail::has_nul(msg.topic) ||
            msg.topic.size() > 65535 || msg.topic.find_first_of("+#") != std::string::npos)
            throw std::invalid_argument("MQTT invalid publish topic");
        require_success(mosquitto_pub_topic_check(msg.topic.c_str()), "publish topic");
        if (msg.body.size() > max_queued_bytes - msg.topic.size())
            throw std::length_error("MQTT message exceeds queue byte limit");
        const auto bytes = msg.topic.size() + msg.body.size();
        std::lock_guard lock(mutex);
        if (!running.load()) throw std::runtime_error("MQTT session stopped");
        if (pending.size() >= max_queued_messages || bytes > max_queued_bytes - pending_bytes)
            throw std::runtime_error("MQTT outbound queue full");
        pending.push_back(std::move(msg));
        pending_bytes += bytes;
    }
    std::optional<Queue::Message> next() {
        std::lock_guard lock(mutex);
        if (pending.empty()) return {};
        auto msg = std::move(pending.front());
        pending.pop_front();
        pending_bytes -= msg.topic.size() + msg.body.size();
        return msg;
    }
};
thread_local const Session* active_session = nullptr;

template<class F> void callback(Session& state, F&& f) noexcept {
    if (!state.running.load()) return;
    try { f(); }
    catch (...) { state.failure = std::current_exception(); state.cancel(); }
}
void on_connect(mosquitto* client, void* context, int result) noexcept {
    auto& state = *static_cast<Session*>(context);
    callback(state, [&] {
        state.connected = result == 0;
        if (result == 3) return; // broker temporarily unavailable
        if (result != 0) throw std::runtime_error("MQTT connection refused: " + std::to_string(result));
        for (const auto& topic : state.options.subscribe_topics)
            require_success(mosquitto_subscribe(client, nullptr, topic.c_str(), state.options.qos), "subscribe");
    });
}
void on_subscribe(mosquitto*, void* context, int, int count, const int* granted) noexcept {
    auto& state = *static_cast<Session*>(context);
    callback(state, [&] {
        for (int i = 0; i < count; ++i)
            if (granted[i] < 0 || granted[i] > 2) throw std::runtime_error("MQTT subscription refused");
    });
}
void on_disconnect(mosquitto*, void* context, int) noexcept {
    auto& state = *static_cast<Session*>(context);
    state.connected = false;
    // QoS 0 has no broker acknowledgment or reconnect delivery guarantee.
    if (state.options.qos == 0) state.in_flight = false;
}
void on_publish(mosquitto*, void* context, int) noexcept {
    static_cast<Session*>(context)->in_flight = false;
}
void on_message(mosquitto*, void* context, const mosquitto_message* incoming) noexcept {
    auto& state = *static_cast<Session*>(context);
    callback(state, [&] {
        if (!state.handler) return;
        Queue::Message msg;
        msg.topic = incoming->topic;
        if (incoming->payloadlen > 0) {
            const auto* data = static_cast<const std::uint8_t*>(incoming->payload);
            msg.body.assign(data, data + incoming->payloadlen);
        }
        state.handler(msg);
    });
}
// libmosquitto 2.x can report hostname verification failure as a generic
// socket error. Its synchronous diagnostic retains the verification reason.
void on_log(mosquitto*, void* context, int level, const char* message) noexcept {
    auto& state = *static_cast<Session*>(context);
    if (level != MOSQ_LOG_ERR || !message) return;
    const std::string_view diagnostic(message);
    if (diagnostic.find("host name verification failed") != std::string_view::npos ||
        diagnostic.find("certificate verify failed") != std::string_view::npos)
        state.tls_verification_failed = true;
}
const char* nullable(const std::string& value) { return value.empty() ? nullptr : value.c_str(); }
void configure(Session& state, const MqttSecurityOptions& security) {
    initialize_library();
    state.client.reset(mosquitto_new(nullable(state.options.client_id), state.options.clean_session, &state));
    if (!state.client) throw std::runtime_error("MQTT client allocation failed");
    auto* client = state.client.get();
    require_success(mosquitto_int_option(client, MOSQ_OPT_PROTOCOL_VERSION, MQTT_PROTOCOL_V311), "protocol version");
    require_success(mosquitto_threaded_set(client, true), "threaded client mode");
    if (!security.username.empty())
        require_success(mosquitto_username_pw_set(client, security.username.c_str(), nullable(security.password)), "authentication options");
    if (state.endpoint.tls) {
        mosquitto_log_callback_set(client, on_log);
        require_success(mosquitto_tls_set(client, nullable(security.ca_file), nullable(security.ca_path),
            nullable(security.certificate_file), nullable(security.private_key_file), [](char*, int, int, void*) -> int { return 0; }), "TLS options");
        require_success(mosquitto_tls_opts_set(client, 1, "tlsv1.2", nullptr), "TLS verification");
        require_success(mosquitto_tls_insecure_set(client, false), "TLS hostname verification");
    }
    for (const auto& topic : state.options.subscribe_topics)
        require_success(mosquitto_sub_topic_check(topic.c_str()), "subscription topic");
    mosquitto_connect_callback_set(client, on_connect);
    mosquitto_disconnect_callback_set(client, on_disconnect);
    mosquitto_subscribe_callback_set(client, on_subscribe);
    mosquitto_publish_callback_set(client, on_publish);
    mosquitto_message_callback_set(client, on_message);
}
bool retryable(int result) {
    return result == MOSQ_ERR_ERRNO || result == MOSQ_ERR_CONN_LOST || result == MOSQ_ERR_NO_CONN ||
           result == MOSQ_ERR_CONN_REFUSED || result == MOSQ_ERR_EAI || result == MOSQ_ERR_KEEPALIVE;
}
void io_main(const std::shared_ptr<Session>& state, std::stop_token token) {
    // No mosquitto_loop_start(): all network operations and callbacks run
    // on this Workers-managed thread, including initial connect/reconnect.
    auto client = std::move(state->client);
    if (!client) return; // a stopped session is not implicitly restarted
    struct Cleanup {
        Session& state;
        ~Cleanup() { state.cancel(); active_session = nullptr; }
    } cleanup{*state};
    active_session = state.get();
    std::stop_callback stop(token, [&] { state->cancel(); });
    bool first = true;
    auto delay = 250ms;
    while (state->running.load()) {
        // libmosquitto 2.0.x lazily initializes shared OpenSSL UI state
        // during TLS connect. Serialize Workers TLS connection setup only.
        static std::mutex tls_connect_mutex;
        std::unique_lock tls_lock(tls_connect_mutex, std::defer_lock);
        if (state->endpoint.tls) tls_lock.lock();
        const int result = first ? mosquitto_connect(client.get(), state->endpoint.host.c_str(), state->endpoint.port, keepalive_seconds)
                                 : mosquitto_reconnect(client.get());
        if (tls_lock.owns_lock()) tls_lock.unlock();
        first = false;
        int loop_result = result;
        while (loop_result == MOSQ_ERR_SUCCESS && state->running.load()) {
            if (state->connected) {
                delay = 250ms;
                if (!state->in_flight) {
                    if (auto msg = state->next()) {
                        state->in_flight = true;
                        // One outstanding publish limits libmosquitto's internal
                        // outbound QoS queue. Completion is not an app-level ack.
                        require_success(mosquitto_publish(client.get(), nullptr, msg->topic.c_str(),
                            static_cast<int>(msg->body.size()), msg->body.data(), state->options.qos, false), "publish");
                    }
                }
            }
            loop_result = mosquitto_loop(client.get(), poll_ms, 1);
        }
        if (state->failure) std::rethrow_exception(state->failure);
        if (state->tls_verification_failed) require_success(MOSQ_ERR_TLS, "certificate verification");
        if (!state->running.load()) break;
        state->connected = false;
        if (state->options.qos == 0) state->in_flight = false;
        if (!retryable(loop_result)) require_success(loop_result, "network loop");
        std::unique_lock lock(state->mutex);
        state->cv.wait_for(lock, delay, [&] { return !state->running.load(); });
        delay = std::min(delay * 2, 4000ms);
    }
    // Best effort DISCONNECT; stop is not a flush or delivery guarantee.
    if (mosquitto_disconnect(client.get()) == MOSQ_ERR_SUCCESS)
        (void)mosquitto_loop(client.get(), 0, 1);
}

class MqttConnector final : public Connector {
public:
    MqttConnector(MqttOptions opt, MqttSecurityOptions security, mqtt_detail::Endpoint endpoint,
                  ThreadOptions thread, std::optional<PoolHandle> pool)
        : options_(std::move(opt)), security_(std::move(security)), endpoint_(std::move(endpoint)),
          thread_(std::move(thread)), pool_(std::move(pool)) {}
    ~MqttConnector() override { try { stop(); } catch (...) {} }
    void start(MessageHandler handler) override {
        if (managed_) stop();
        auto state = std::make_shared<Session>(options_, endpoint_, std::move(handler));
        configure(*state, security_);
        auto body = [state](std::stop_token token) { io_main(state, token); };
        session_.store(state);
        try {
            auto thread = pool_ ? pool_->create_thread(thread_, std::move(body))
                                : Workers::create_thread(thread_, std::move(body));
            if (!thread) throw std::runtime_error("MQTT managed network thread startup failed");
            managed_.emplace(std::move(thread));
        } catch (...) {
            state->cancel(); session_.store(nullptr); throw;
        }
    }
    void stop() override {
        if (auto state = session_.load()) {
            state->cancel();
            if (active_session == state.get()) throw std::runtime_error("MQTT cannot join its own network thread");
        }
        if (managed_) {
            auto status = managed_->stop();
            if (status) status = managed_->remove();
            if (!status && status.code != ErrorCode::stale_handle)
                throw std::runtime_error("MQTT managed network thread cleanup pending");
            managed_.reset();
        }
        session_.store(nullptr);
    }
    void publish(Queue::Message msg) override {
        auto state = session_.load();
        if (!state) throw std::runtime_error("MQTT connector not started");
        state->enqueue(std::move(msg));
    }
    std::string id() const override { return options_.id; }
private:
    MqttOptions options_;
    MqttSecurityOptions security_;
    mqtt_detail::Endpoint endpoint_;
    ThreadOptions thread_;
    std::optional<PoolHandle> pool_;
    std::optional<ThreadHandle> managed_;
    std::atomic<std::shared_ptr<Session>> session_;
};
ConnectorPtr create(const MqttOptions& opt, const MqttSecurityOptions& security,
                    const ThreadOptions& thread, std::optional<PoolHandle> pool = {}) noexcept {
    try {
        auto endpoint = mqtt_detail::endpoint(opt.broker_uri);
        if (!endpoint || !mqtt_detail::valid(opt, security, *endpoint)) return nullptr;
        return std::make_unique<MqttConnector>(opt, security, std::move(*endpoint), thread, std::move(pool));
    } catch (...) { return nullptr; }
}
} // namespace
ConnectorPtr make_mqtt(const MqttOptions& opt) noexcept { return create(opt, {}, {}); }
ConnectorPtr make_mqtt(const MqttOptions& opt, const ThreadOptions& thread) noexcept { return create(opt, {}, thread); }
ConnectorPtr make_mqtt(const MqttOptions& opt, const ThreadOptions& thread, const PoolHandle& pool) noexcept { return create(opt, {}, thread, pool); }
ConnectorPtr make_mqtt(const MqttOptions& opt, const MqttSecurityOptions& security) noexcept { return create(opt, security, {}); }
ConnectorPtr make_mqtt(const MqttOptions& opt, const MqttSecurityOptions& security, const ThreadOptions& thread) noexcept { return create(opt, security, thread); }
ConnectorPtr make_mqtt(const MqttOptions& opt, const MqttSecurityOptions& security, const ThreadOptions& thread, const PoolHandle& pool) noexcept { return create(opt, security, thread, pool); }
} // namespace Workers::Multinode
#endif
