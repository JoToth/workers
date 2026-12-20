#include <catch2/catch_test_macros.hpp>

#include <Workers/multinode/connectors.hpp>
#include <Workers/queue/message.hpp>
#include <Workers/process/process_worker.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

TEST_CASE("In-process endpoints transfer binary messages in both directions and keep identities",
          "[workers][multinode][coverage]") {
    using namespace Workers::Multinode;
    auto link = make_inproc_link();
    REQUIRE(link != nullptr);
    auto first = make_inproc(link, InprocOptions{.id = "first", .endpoint = 0});
    auto second = make_inproc(link, InprocOptions{.id = "second", .endpoint = 1});
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    REQUIRE(first->id() == "first");
    REQUIRE(second->id() == "second");

    std::atomic<bool> first_received{false};
    std::atomic<bool> second_received{false};
    const std::vector<std::uint8_t> bytes{0, 255, 42};
    first->start([&](const Workers::Queue::Message& message) {
        if (message.topic == "second-to-first" && message.body == bytes)
            first_received.store(true, std::memory_order_release);
    });
    second->start([&](const Workers::Queue::Message& message) {
        if (message.topic == "first-to-second" && message.body == bytes)
            second_received.store(true, std::memory_order_release);
    });

    first->publish(Workers::Queue::Message{"first-to-second", bytes});
    second->publish(Workers::Queue::Message{"second-to-first", bytes});

    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline &&
           (!first_received.load(std::memory_order_acquire) ||
            !second_received.load(std::memory_order_acquire))) {
        std::this_thread::sleep_for(1ms);
    }
    const bool got_first = first_received.load(std::memory_order_acquire);
    const bool got_second = second_received.load(std::memory_order_acquire);
    first->stop();
    second->stop();
    REQUIRE(got_first);
    REQUIRE(got_second);
}

TEST_CASE("In-process factory rejects missing link and invalid endpoint",
          "[workers][multinode][coverage]") {
    using namespace Workers::Multinode;
    REQUIRE(make_inproc({}, InprocOptions{.id = "none", .endpoint = 0}) == nullptr);
    auto link = make_inproc_link();
    REQUIRE(make_inproc(link, InprocOptions{.id = "bad", .endpoint = -1}) == nullptr);
    REQUIRE(make_inproc(link, InprocOptions{.id = "bad", .endpoint = 2}) == nullptr);
}

TEST_CASE("Process errors are distinguishable from success without starting a child",
          "[process][coverage]") {
    using namespace Workers::process;
    const Status ok{};
    const Status error{ErrorCode::invalid_configuration, "invalid"};
    REQUIRE(static_cast<bool>(ok));
    REQUIRE_FALSE(static_cast<bool>(error));
}

TEST_CASE("Missing process executable is rejected as invalid configuration",
          "[process][coverage]") {
    using namespace Workers::process;
    ProcessSpec config{}; config.legacy_request_reply = true;
    ProcessWorker worker(config);
    REQUIRE(worker.start().code == ErrorCode::invalid_configuration);
    REQUIRE(worker.state() == State::failed);
}

TEST_CASE("Process status boolean conversion distinguishes success and failure", "[coverage][process]") {
  using namespace Workers::process;
  const Status success{};
  const Status failure{ErrorCode::transport_error, "injected failure"};
  REQUIRE(static_cast<bool>(success));
  REQUIRE_FALSE(static_cast<bool>(failure));
}
