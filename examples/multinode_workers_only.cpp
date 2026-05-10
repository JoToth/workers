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

#include <Workers/multinode/connectors.hpp>
#include <Workers/worker/thread_pool.hpp>

#include <chrono>
#include <functional>
#include <iostream>
#include <string_view>
#include <thread>

static std::size_t route_worker(std::string_view key, std::size_t workers) {
  std::hash<std::string_view> h;
  return workers ? (h(key) % workers) : 0;
}

int main() {
  using namespace Workers;

  auto link = Multinode::make_inproc_link();
  auto client = Multinode::make_inproc(link, Multinode::InprocOptions{.id="client", .endpoint=0});
  auto server = Multinode::make_inproc(link, Multinode::InprocOptions{.id="server", .endpoint=1});

  if (!client || !server) {
    std::cout << "Multinode not available (compiled out).\n";
    return 0;
  }

  Worker::ThreadPool pool(Worker::ThreadPoolOptions{.pin_threads=false, .prefer_cache_local=true, .enable_steal=true});

  server->start([&](const Queue::Message& m){
    // Interpret each message as a work request. Route sticky by topic.
    auto wid = route_worker(m.topic, pool.worker_count());
    pool.submit_to(*pool.try_get_worker(wid), [t=m.topic, sz=m.body.size()] {
      volatile std::uint64_t x = 0;
      for (std::size_t i=0;i<100000;++i) x += (sz + i);
      (void)x;
    });
  });

  client->start([](const Queue::Message&){ /* no inbound */ });

  for (int i=0;i<20;++i) {
    client->publish(Queue::Message{ (i%2==0)?"hot":"cold", {1,2,3,4} });
  }

  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  client->stop();
  server->stop();
  return 0;
}
