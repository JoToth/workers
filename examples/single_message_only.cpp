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

#include <chrono>
#include <iostream>
#include <stop_token>
#include <thread>

int main() {
  using namespace Workers::Queue;

  MpmcQueue<Message> q;
  std::jthread producer([&](std::stop_token st){
    int n = 0;
    while (!st.stop_requested() && n < 10) {
      Message m;
      m.topic = "demo";
      m.body = {static_cast<std::uint8_t>(n)};
      q.push(std::move(m));
      ++n;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    q.notify_all();
  });

  std::jthread consumer([&](std::stop_token st){
    while (!st.stop_requested()) {
      Queue::Message m;
      if (q.pop(st, m) != Queue::PopResult::ok) break;
      std::cout << "got topic=" << m.topic << " byte=" << int(m.body[0]) << "\n";
    }
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  return 0;
}
