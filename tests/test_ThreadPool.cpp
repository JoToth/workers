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
    TEST_ASSERT(std::forward<F>(f)());
  } else {
    std::forward<F>(f)();
  }
}

class ThreadPoolSuite : public Test::Suite {
public:
  ThreadPoolSuite() {
    TEST_ADD(ThreadPoolSuite::worker_count_matches);
    TEST_ADD(ThreadPoolSuite::executes_tasks);
    TEST_ADD(ThreadPoolSuite::try_get_worker_validates_indices);
    TEST_ADD(ThreadPoolSuite::sticky_runs_on_expected_worker);
    TEST_ADD(ThreadPoolSuite::worker_handle_exposes_stable_id);
    TEST_ADD(ThreadPoolSuite::current_worker_id_reports_runtime_context_only);
    TEST_ADD(ThreadPoolSuite::accepts_move_only_tasks);
    TEST_ADD(ThreadPoolSuite::concurrent_submitters);
    TEST_ADD(ThreadPoolSuite::close_stops_accepting_new_tasks);
    TEST_ADD(ThreadPoolSuite::request_stop_stops_accepting_new_tasks);
  }

  void worker_count_matches() {
    ThreadPool p;
    const auto expected = std::max<std::size_t>(1, logical_cpu_count() * Workers::ThreadsPerCpuCore);
    TEST_ASSERT(p.worker_count() == expected);
  }

  void executes_tasks() {
    ThreadPool p;
    std::atomic<int> hit{0};

    for (int i=0;i<1000;++i) {
      assert_submit_ok([&]{ return p.submit([&]{ hit.fetch_add(1, std::memory_order_relaxed); }); });
    }

    TEST_ASSERT(Workers::TestUtil::wait_until([&]{ return hit.load(std::memory_order_relaxed) == 1000; },
                                              std::chrono::milliseconds(500)));
  }

  void try_get_worker_validates_indices() {
    ThreadPool p;

    auto valid = p.try_get_worker(0);
    TEST_ASSERT(valid.has_value());
    TEST_ASSERT(valid->index() == 0);
    TEST_ASSERT(valid->id() == 0);

    auto invalid = p.try_get_worker(p.worker_count());
    TEST_ASSERT(!invalid.has_value());
  }

  void worker_handle_exposes_stable_id() {
    ThreadPool p;
    auto worker = p.try_get_worker(0);
    TEST_ASSERT(worker.has_value());
    TEST_ASSERT(worker->id() == 0);
    TEST_ASSERT(worker->index() == worker->id());
  }

  void current_worker_id_reports_runtime_context_only() {
    TEST_ASSERT(!current_worker_id().has_value());

    ThreadPool p;
    std::atomic<int> saw_expected{0};

    auto worker = p.try_get_worker(0);
    TEST_ASSERT(worker.has_value());
    const auto expected_id = worker->id();

    assert_submit_ok([&]{
      return p.submit_to(*worker, [&]{
        auto wid = current_worker_id();
        if (wid && *wid == expected_id) {
          saw_expected.store(1, std::memory_order_relaxed);
        }
      });
    });

    TEST_ASSERT(Workers::TestUtil::wait_until([&]{ return saw_expected.load(std::memory_order_relaxed) == 1; },
                                              std::chrono::milliseconds(500)));
    TEST_ASSERT(!current_worker_id().has_value());
  }

  void sticky_runs_on_expected_worker() {
    ThreadPool p;
    if (p.worker_count() == 0) { TEST_ASSERT(false); return; }

    std::atomic<int> ok{0};
    const std::size_t target = 0;

    for (int i=0;i<200;++i) {
      auto worker = p.try_get_worker(target);
      TEST_ASSERT(worker.has_value());
      assert_submit_ok([&]{
        return p.submit_to(*worker, [&]{
          auto wid = current_worker_id();
          if (wid && *wid == target) ok.fetch_add(1, std::memory_order_relaxed);
        });
      });
    }

    TEST_ASSERT(Workers::TestUtil::wait_until([&]{ return ok.load() == 200; }, std::chrono::milliseconds(750)));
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

    TEST_ASSERT(!payload);
    TEST_ASSERT(Workers::TestUtil::wait_until([&]{ return hit.load(std::memory_order_relaxed) == 1; },
                                              std::chrono::milliseconds(500)));
  }

  void close_stops_accepting_new_tasks() {
    ThreadPool p;
    std::atomic<int> hit{0};

    assert_submit_ok([&]{ return p.submit([&]{ hit.fetch_add(1, std::memory_order_relaxed); }); });
    p.close();

    TEST_ASSERT(!p.accepting());
    TEST_ASSERT(!p.submit([&]{ hit.fetch_add(1, std::memory_order_relaxed); }));
    TEST_ASSERT(Workers::TestUtil::wait_until([&]{ return hit.load(std::memory_order_relaxed) == 1; },
                                              std::chrono::milliseconds(500)));
  }

  void request_stop_stops_accepting_new_tasks() {
    ThreadPool p;
    p.request_stop();

    TEST_ASSERT(!p.accepting());
    TEST_ASSERT(!p.submit([]{}));

    auto worker = p.try_get_worker(0);
    TEST_ASSERT(worker.has_value());
    TEST_ASSERT(!p.submit_to(*worker, []{}));
  }

  void concurrent_submitters() {
    ThreadPool p;
    std::atomic<int> hit{0};

    constexpr int submitters = 8;
    constexpr int per = 1000;

    std::vector<std::jthread> ts;
    for (int i=0;i<submitters;++i) {
      ts.emplace_back([&](std::stop_token){
        for (int j=0;j<per;++j) {
          assert_submit_ok([&]{ return p.submit([&]{ hit.fetch_add(1, std::memory_order_relaxed); }); });
        }
      });
    }

    TEST_ASSERT(Workers::TestUtil::wait_until([&]{ return hit.load() == submitters*per; },
                                              std::chrono::milliseconds(1500)));
  }
};

static ThreadPoolSuite suite;
