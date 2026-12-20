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
#include "../execution/identity_sequence.hpp"

#include <algorithm>
#include <stdexcept>
#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace Workers::Worker {

namespace {
  thread_local std::optional<std::size_t> tls_worker_id = std::nullopt;
  thread_local const ThreadPool* tls_pool = nullptr;
  execution::detail::IdentitySequence pool_ids{1};
}

std::optional<std::size_t> current_worker_id() noexcept {
  return tls_worker_id;
}


ThreadPool::ThreadPool(ThreadPoolOptions opt) : opt_(std::move(opt)), owner_(pool_ids.next_or_throw()) {
  const auto cpus = logical_cpu_count();
  const auto nworkers = opt_.thread_count ? opt_.thread_count : std::max<std::size_t>(1, cpus * Workers::ThreadsPerCpuCore);

  if (opt_.affinity.size() > nworkers || !Workers::detail::valid_affinity(opt_.affinity))
    throw std::invalid_argument("Invalid ThreadPool affinity");
#if defined(__linux__)
  for (auto cpu : opt_.affinity)
    if (cpu >= CPU_SETSIZE) throw std::invalid_argument("CPU index outside affinity mask");
#else
  if (!opt_.affinity.empty()) throw std::invalid_argument("Explicit affinity is unsupported on this platform");
#endif

  workers_.reserve(nworkers);
  for (std::size_t i = 0; i < nworkers; ++i) {
    workers_.push_back(std::make_unique<WorkerState>());
  }

  try {
    for (std::size_t i = 0; i < nworkers; ++i) {
      worker(i).thread = std::jthread([this, i](std::stop_token st) {
        if (opt_.pin_threads && opt_.affinity.empty()) {
          const auto cpu = i % logical_cpu_count();
          (void)pin_this_thread_to_cpu(cpu);
        }
        worker_main(i, st);
      });
#if defined(__linux__)
      if (!opt_.affinity.empty()) {
        cpu_set_t wanted, actual;
        CPU_ZERO(&wanted);
        CPU_SET(opt_.affinity[i % opt_.affinity.size()], &wanted);
        auto thread = worker(i).thread.native_handle();
        if (pthread_setaffinity_np(thread, sizeof(wanted), &wanted) != 0 ||
            pthread_getaffinity_np(thread, sizeof(actual), &actual) != 0 || !CPU_EQUAL(&wanted, &actual))
          throw std::runtime_error("Required CPU affinity could not be established");
      }
#endif
    }
  } catch (...) {
    request_stop();
    for (auto& w : workers_) if (w->thread.joinable()) w->thread.join();
    throw;
  }
}

ThreadPool::~ThreadPool() {
  request_stop();
  // Every worker can inspect/steal from another worker's queue. Joining only
  // as each WorkerState is destroyed would free earlier queues while later
  // workers can still be running. Join *all* workers before any queue dies.
  for (auto& w : workers_) {
    if (w->thread.joinable()) w->thread.join();
  }
}

std::optional<ThreadPool::WorkerHandle> ThreadPool::try_get_worker(std::size_t worker_id) const noexcept {
  if (worker_id >= workers_.size()) return std::nullopt;
  return WorkerHandle{worker_id, owner_};
}


bool ThreadPool::submit_task(Task t) {
  if (workers_.empty()) return false;
  if (!accepting_.load(std::memory_order_acquire)) return false;

  if (opt_.max_outstanding) {
    auto count = outstanding_.load(std::memory_order_relaxed);
    do {
      if (count >= opt_.max_outstanding) return false;
    } while (!outstanding_.compare_exchange_weak(count, count + 1, std::memory_order_relaxed));
    t.permit.reset(&outstanding_);
  }

  std::size_t target;
  if (t.preferred_worker && *t.preferred_worker < workers_.size()) {
    target = *t.preferred_worker;
  } else {
    target = rr_.fetch_add(1, std::memory_order_relaxed) % workers_.size();
  }

  return worker(target).q.push_ordered(std::move(t), [](const Task& a, const Task& b) noexcept {
    return a.priority > b.priority;
  });
}

void ThreadPool::close() noexcept {
  accepting_.store(false, std::memory_order_release);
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

bool ThreadPool::on_worker_thread() const noexcept { return tls_pool == this; }

bool ThreadPool::drain() {
  if (on_worker_thread()) return false;
  close();
  for (auto& w : workers_) if (w->thread.joinable()) w->thread.join();
  return true;
}

void ThreadPool::execute(Task& item) noexcept {
  try { if (item) item(); }
  catch (...) {
    if (opt_.on_task_error) {
      try { opt_.on_task_error(std::current_exception()); } catch (...) {}
    }
  }
  item.fn.reset();
  item.permit.reset();
}

void ThreadPool::worker_main(std::size_t worker_id, std::stop_token st) {
  tls_worker_id = worker_id;
  tls_pool = this;
  while (!st.stop_requested()) {
    Task item;
    const auto pop_result = worker(worker_id).q.pop(st, item);
    if (pop_result != Queue::PopResult::ok) break;

    execute(item);

    if (!opt_.enable_steal || !opt_.prefer_cache_local) continue;

    if (worker(worker_id).q.size() == 0) {
      Task stolen;
      for (std::size_t j = 0; j < workers_.size(); ++j) {
        if (j == worker_id) continue;
        if (worker(j).q.try_pop_if(stolen, [this](const Task& task) {
            return !task.strict && (!opt_.steal_preferred_only || task.preferred_worker.has_value());
          })) {
          execute(stolen);
          break;
        }
      }
    }
  }
}

} // namespace Workers::Worker
