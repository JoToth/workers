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

#include <Workers/worker/thread_pool.hpp>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <iostream>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>
#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#endif

namespace {
constexpr std::size_t max_tasks = 100000;
struct Options {
  std::size_t tasks = 0;
  bool pin = false;
};

bool parse_options(int argc, char** argv, Options& options) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--tasks" && options.tasks == 0 && i + 1 < argc) {
      const std::string_view value(argv[++i]);
      const auto end = value.data() + value.size();
      const auto result = std::from_chars(value.data(), end, options.tasks);
      if (result.ec != std::errc{} || result.ptr != end ||
          options.tasks == 0 || options.tasks > max_tasks) return false;
    } else if (arg == "--pin" && !options.pin) {
      options.pin = true;
    } else {
      return false;
    }
  }
  return options.tasks != 0;
}

bool observes_single_cpu() noexcept {
#ifdef __linux__
  cpu_set_t mask;
  CPU_ZERO(&mask);
  return pthread_getaffinity_np(pthread_self(), sizeof(mask), &mask) == 0 &&
         CPU_COUNT(&mask) == 1;
#else
  return false;
#endif
}

struct Results {
  explicit Results(std::size_t n) : visits(n, 0) {}
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<unsigned> visits;
  std::size_t completed = 0;
  std::size_t sticky_completed = 0;
  std::size_t single_cpu = 0;
  std::uint64_t checksum = 0;
  bool routing_ok = true;
  bool unexpected_after_close = false;
};

int run(const Options& options) {
  using namespace Workers::Worker;
  // State outlives the pool, including exceptional and timeout paths.
  Results results(options.tasks);
  bool rejected = false;
  {
    ThreadPool pool(ThreadPoolOptions{.pin_threads = options.pin,
                                      .prefer_cache_local = true,
                                      .enable_steal = false});
    const auto workers = pool.worker_count();
    std::cout << "Workers: " << workers << '\n';
    const auto sticky_worker = pool.try_get_worker(0);
    if (!sticky_worker || workers == 0) {
      std::cerr << "Worker pool unavailable\n";
      return 1;
    }

    std::size_t round_robin = 0;
    for (std::size_t i = 1; i <= options.tasks; ++i) {
      const bool sticky = i % 2 == 0;
      const auto expected_worker = sticky ? sticky_worker->id() : round_robin++ % workers;
      auto task = [&results, i, sticky, expected_worker] {
        const auto worker = current_worker_id();
        const bool single_cpu = observes_single_cpu();
        const auto value = static_cast<std::uint64_t>(i) * i;
        {
          std::lock_guard lock(results.mutex);
          ++results.visits[i - 1];
          ++results.completed;
          results.checksum += value;
          results.routing_ok &= worker.has_value() && *worker == expected_worker;
          if (sticky && worker && *worker == expected_worker) ++results.sticky_completed;
          if (single_cpu) ++results.single_cpu;
        }
        results.changed.notify_one();
      };
      const bool accepted = sticky ? pool.submit_to(*sticky_worker, std::move(task))
                                   : pool.submit(std::move(task));
      if (!accepted) {
        std::cerr << "Task submission rejected: " << i << '\n';
        return 1;
      }
    }

    pool.close();
    rejected = !pool.submit([&results] {
      std::lock_guard lock(results.mutex);
      results.unexpected_after_close = true;
    });
    if (!rejected || pool.accepting()) {
      std::cerr << "Pool accepted work after close\n";
      return 1;
    }
    std::unique_lock lock(results.mutex);
    if (!results.changed.wait_for(lock, std::chrono::seconds(10), [&] {
          return results.completed >= options.tasks;
        })) {
      std::cerr << "Completion deadline exceeded\n";
      return 1;
    }
    // Unlock before the pool destructor joins workers.
  }

  const auto n = static_cast<std::uint64_t>(options.tasks);
  const auto expected_checksum = n * (n + 1) * (2 * n + 1) / 6;
  bool exactly_once = true;
  for (const auto count : results.visits) exactly_once &= count == 1;
  if (!exactly_once || !results.routing_ok || results.completed != options.tasks ||
      results.checksum != expected_checksum || results.sticky_completed != options.tasks / 2 ||
      results.unexpected_after_close || results.single_cpu > results.completed) {
    std::cerr << "Workload verification failed\n";
    return 1;
  }
  std::cout << "tasks=" << options.tasks << " completed=" << results.completed
            << " checksum=" << results.checksum
            << " sticky_completed=" << results.sticky_completed
            << " rejected_after_close=" << rejected
            << " affinity_requested=" << options.pin << '\n'
            << "affinity_single_cpu_observations=" << results.single_cpu << '\n';
  return 0;
}
} // namespace

int main(int argc, char** argv) {
  Options options;
  if (!parse_options(argc, argv, options)) {
    std::cerr << "Usage: parallel_task_processor --tasks N [--pin] (1 <= N <= 100000)\n";
    return 2;
  }
  try {
    return run(options);
  } catch (const std::exception& error) {
    std::cerr << "Application error: " << error.what() << '\n';
    return 1;
  }
}
