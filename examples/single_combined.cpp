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

#include <Workers/queue/mpmc_queue.hpp>
#include <Workers/queue/message.hpp>
#include <Workers/worker/thread_pool.hpp>

#include <chrono>
#include <functional>
#include <iostream>
#include <stop_token>
#include <string_view>
#include <thread>

static std::size_t topic_worker(std::string_view topic, std::size_t workers) {
  std::hash<std::string_view> h;
  return workers ? (h(topic) % workers) : 0;
}

int main() {
  using namespace Workers;

  Queue::MpmcQueue<Queue::Message> q;
  Worker::ThreadPool pool(Worker::ThreadPoolOptions{.pin_threads=false, .prefer_cache_local=true, .enable_steal=true});

  std::jthread producer([&](std::stop_token st){
    for (int i = 0; i < 50 && !st.stop_requested(); ++i) {
      Queue::Message m;
      m.topic = (i % 2 == 0) ? "hot" : "cold";
      m.body = {static_cast<std::uint8_t>(i)};
      q.push(std::move(m));
    }
    q.notify_all();
  });

  std::jthread dispatcher([&](std::stop_token st){
    while (!st.stop_requested()) {
      Queue::Message m;
      if (q.pop(st, m) != Queue::PopResult::ok) break;

      auto wid = topic_worker(m.topic, pool.worker_count());
      pool.submit_to(*pool.try_get_worker(wid), [topic=m.topic, b=m.body[0]]{
        // simulate work
        volatile std::uint64_t x = b;
        for (int k=0;k<20000;++k) x += k;
        (void)x;
      });
    }
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  return 0;
}
