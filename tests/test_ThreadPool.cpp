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
#include <Workers/worker/thread_pool.hpp>

#include <atomic>
#include <chrono>
#include <thread>
#include <type_traits>
#include <memory>
#include <utility>
#include <vector>

#include "test_util.hpp"

using namespace Workers::Worker;

template <class F>
void assert_submit_ok(F&& f) {
  if constexpr (std::is_same_v<std::invoke_result_t<F>, bool>) {
    REQUIRE(std::forward<F>(f)());
  } else {
    std::forward<F>(f)();
  }
}

class ThreadPoolSuite {
public:

  void worker_count_matches() {
    ThreadPool p;
    const auto expected = std::max<std::size_t>(1, logical_cpu_count() * Workers::ThreadsPerCpuCore);
    REQUIRE(p.worker_count() == expected);
  }

  void executes_tasks() {
    ThreadPool p;
    std::atomic<int> hit{0};

    for (int i=0;i<1000;++i) {
      assert_submit_ok([&]{ return p.submit([&]{ hit.fetch_add(1, std::memory_order_relaxed); }); });
    }

    REQUIRE(Workers::TestUtil::wait_until([&]{ return hit.load(std::memory_order_relaxed) == 1000; },
                                              std::chrono::milliseconds(500)));
  }

  void try_get_worker_validates_indices() {
    ThreadPool p;

    auto valid = p.try_get_worker(0);
    REQUIRE(valid.has_value());
    REQUIRE(valid->index() == 0);
    REQUIRE(valid->id() == 0);

    auto invalid = p.try_get_worker(p.worker_count());
    REQUIRE(!invalid.has_value());
  }

  void worker_handle_exposes_stable_id() {
    ThreadPool p;
    auto worker = p.try_get_worker(0);
    REQUIRE(worker.has_value());
    REQUIRE(worker->id() == 0);
    REQUIRE(worker->index() == worker->id());
  }

  void current_worker_id_reports_runtime_context_only() {
    REQUIRE(!current_worker_id().has_value());

    ThreadPool p;
    std::atomic<int> saw_expected{0};

    auto worker = p.try_get_worker(0);
    REQUIRE(worker.has_value());
    const auto expected_id = worker->id();

    assert_submit_ok([&]{
      return p.submit_to(*worker, [&]{
        auto wid = current_worker_id();
        if (wid && *wid == expected_id) {
          saw_expected.store(1, std::memory_order_relaxed);
        }
      });
    });

    REQUIRE(Workers::TestUtil::wait_until([&]{ return saw_expected.load(std::memory_order_relaxed) == 1; },
                                              std::chrono::milliseconds(500)));
    REQUIRE(!current_worker_id().has_value());
  }

  void sticky_runs_on_expected_worker() {
    ThreadPool p;
    if (p.worker_count() == 0) { REQUIRE(false); return; }

    std::atomic<int> ok{0};
    const std::size_t target = 0;

    for (int i=0;i<200;++i) {
      auto worker = p.try_get_worker(target);
      REQUIRE(worker.has_value());
      assert_submit_ok([&]{
        return p.submit_to(*worker, [&]{
          auto wid = current_worker_id();
          if (wid && *wid == target) ok.fetch_add(1, std::memory_order_relaxed);
        });
      });
    }

    REQUIRE(Workers::TestUtil::wait_until([&]{ return ok.load() == 200; }, std::chrono::milliseconds(750)));
  }


  void accepts_move_only_tasks() {
    ThreadPool p;
    std::atomic<int> hit{0};

    auto payload = std::make_unique<int>(7);
    assert_submit_ok([&]{
      return p.submit([payload = std::move(payload), &hit]() mutable {
        if (payload && *payload == 7) hit.fetch_add(1, std::memory_order_relaxed);
      });
    });

    REQUIRE(!payload);
    REQUIRE(Workers::TestUtil::wait_until([&]{ return hit.load(std::memory_order_relaxed) == 1; },
                                              std::chrono::milliseconds(500)));
  }

  void close_stops_accepting_new_tasks() {
    ThreadPool p;
    std::atomic<int> hit{0};

    assert_submit_ok([&]{ return p.submit([&]{ hit.fetch_add(1, std::memory_order_relaxed); }); });
    p.close();

    REQUIRE(!p.accepting());
    REQUIRE(!p.submit([&]{ hit.fetch_add(1, std::memory_order_relaxed); }));
    REQUIRE(Workers::TestUtil::wait_until([&]{ return hit.load(std::memory_order_relaxed) == 1; },
                                              std::chrono::milliseconds(500)));
  }

  void request_stop_stops_accepting_new_tasks() {
    ThreadPool p;
    p.request_stop();

    REQUIRE(!p.accepting());
    REQUIRE(!p.submit([]{}));

    auto worker = p.try_get_worker(0);
    REQUIRE(worker.has_value());
    REQUIRE(!p.submit_to(*worker, []{}));
  }

  void concurrent_submitters() {
    ThreadPool p;
    std::atomic<int> hit{0};

    constexpr int submitters = 8;
    constexpr int per = 1000;

    std::atomic<int> rejected_submissions{0};
    std::vector<std::jthread> ts;
    for (int i=0;i<submitters;++i) {
      ts.emplace_back([&](std::stop_token){
        for (int j=0;j<per;++j) {
          if (!p.submit([&]{ hit.fetch_add(1, std::memory_order_relaxed); })) {
            rejected_submissions.fetch_add(1, std::memory_order_relaxed);
          }
        }
      });
    }

    for (auto& t : ts) t.join();
    const bool completed = Workers::TestUtil::wait_until(
        [&]{ return hit.load() == submitters*per; }, std::chrono::milliseconds(1500));
    REQUIRE(rejected_submissions.load(std::memory_order_relaxed) == 0);
    REQUIRE(completed);
  }
};


// Regression: the pool must join all workers before any queue/condition
// variable is destroyed, including when work stealing is enabled.
TEST_CASE("ThreadPool destruction joins workers before freeing queues", "[workers][thread-pool][lifecycle]") {
  for (int iteration = 0; iteration < 24; ++iteration) {
    ThreadPoolOptions options{};
    options.enable_steal = true;
    options.prefer_cache_local = true;
    ThreadPool pool{options};
    REQUIRE(pool.worker_count() >= 1);
    pool.request_stop();
    // Destructor must remain safe while worker threads are winding down.
  }
}

TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::worker_count_matches", "[workers][legacy-migrated]") { worker_count_matches(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::executes_tasks", "[workers][legacy-migrated]") { executes_tasks(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::try_get_worker_validates_indices", "[workers][legacy-migrated]") { try_get_worker_validates_indices(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::sticky_runs_on_expected_worker", "[workers][legacy-migrated]") { sticky_runs_on_expected_worker(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::worker_handle_exposes_stable_id", "[workers][legacy-migrated]") { worker_handle_exposes_stable_id(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::current_worker_id_reports_runtime_context_only", "[workers][legacy-migrated]") { current_worker_id_reports_runtime_context_only(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::accepts_move_only_tasks", "[workers][legacy-migrated]") { accepts_move_only_tasks(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::concurrent_submitters", "[workers][legacy-migrated]") { concurrent_submitters(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::close_stops_accepting_new_tasks", "[workers][legacy-migrated]") { close_stops_accepting_new_tasks(); }
TEST_CASE_METHOD(ThreadPoolSuite, "ThreadPoolSuite::request_stop_stops_accepting_new_tasks", "[workers][legacy-migrated]") { request_stop_stops_accepting_new_tasks(); }

#if defined(__linux__)
TEST_CASE("Thread pool optionally attempts CPU pinning", "[workers][coverage][affinity]") {
  ThreadPoolOptions options{};
  options.pin_threads = true;
  ThreadPool pool{options};
  std::atomic<bool> ran{false};
  REQUIRE(pool.submit([&] { ran.store(true, std::memory_order_release); }));
  REQUIRE(Workers::TestUtil::wait_until([&] { return ran.load(std::memory_order_acquire); },
                                        std::chrono::seconds(3)));
}
#endif
