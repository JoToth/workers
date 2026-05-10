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

#include "Workers/worker/thread_pool.hpp"

#include "Workers/config.hpp"

#include <algorithm>

namespace Workers::Worker {

namespace {
  thread_local std::optional<std::size_t> tls_worker_id = std::nullopt;
}

std::optional<std::size_t> current_worker_id() noexcept {
  return tls_worker_id;
}


ThreadPool::ThreadPool(ThreadPoolOptions opt) : opt_(opt) {
  const auto cpus = logical_cpu_count();
  const auto nworkers = std::max<std::size_t>(1, cpus * Workers::ThreadsPerCpuCore);

  workers_.reserve(nworkers);
  for (std::size_t i = 0; i < nworkers; ++i) {
    workers_.push_back(std::make_unique<WorkerState>());
  }

  for (std::size_t i = 0; i < nworkers; ++i) {
    worker(i).thread = std::jthread([this, i](std::stop_token st) {
      if (opt_.pin_threads) {
        const auto cpu = i % logical_cpu_count();
        (void)pin_this_thread_to_cpu(cpu);
      }
      worker_main(i, st);
    });
  }
}

ThreadPool::~ThreadPool() {
  request_stop();
}

std::optional<ThreadPool::WorkerHandle> ThreadPool::try_get_worker(std::size_t worker_id) const noexcept {
  if (worker_id >= workers_.size()) return std::nullopt;
  return WorkerHandle{worker_id};
}


bool ThreadPool::submit_task(Task t) {
  if (workers_.empty()) return false;
  if (!accepting_.load(std::memory_order_acquire)) return false;

  std::size_t target;
  if (t.preferred_worker && *t.preferred_worker < workers_.size()) {
    target = *t.preferred_worker;
  } else {
    target = rr_.fetch_add(1, std::memory_order_relaxed) % workers_.size();
  }

  return worker(target).q.push(std::move(t));
}

void ThreadPool::close() noexcept {
  const bool was_accepting = accepting_.exchange(false, std::memory_order_acq_rel);
  if (!was_accepting) return;
  for (auto& w : workers_) {
    w->q.close();
  }
}

void ThreadPool::request_stop() noexcept {
  const bool was_accepting = accepting_.exchange(false, std::memory_order_acq_rel);
  if (!was_accepting) {
    for (auto& w : workers_) {
      if (w->thread.joinable()) w->thread.request_stop();
      w->q.close();
    }
    return;
  }

  for (auto& w : workers_) {
    if (w->thread.joinable()) w->thread.request_stop();
  }
  for (auto& w : workers_) {
    w->q.close();
  }
}

void ThreadPool::worker_main(std::size_t worker_id, std::stop_token st) {
  tls_worker_id = worker_id;
  while (!st.stop_requested()) {
    Task item;
    const auto pop_result = worker(worker_id).q.pop(st, item);
    if (pop_result != Queue::PopResult::ok) break;

    if (item) item();

    if (!opt_.enable_steal || !opt_.prefer_cache_local) continue;

    if (worker(worker_id).q.size() == 0) {
      Task stolen;
      for (std::size_t j = 0; j < workers_.size(); ++j) {
        if (j == worker_id) continue;
        if (worker(j).q.try_pop(stolen)) {
          if (stolen) stolen();
          break;
        }
      }
    }
  }
}

} // namespace Workers::Worker
