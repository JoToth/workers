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

#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <thread>
#include <stop_token>

int main(int, char**) {
  // Global watchdog: prevents intermittent hangs from stalling CI/dev loops.
  // Configure with WORKERS_TEST_WATCHDOG_MS (default 15000ms).
  long watchdog_ms = 15000;
  if (const char* env = std::getenv("WORKERS_TEST_WATCHDOG_MS")) {
    char* end = nullptr;
    long v = std::strtol(env, &end, 10);
    if (end && *end == '\0' && v > 0) watchdog_ms = v;
  }

  std::jthread watchdog([&](std::stop_token st){
    using namespace std::chrono_literals;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(watchdog_ms);
    while (!st.stop_requested()) {
      if (std::chrono::steady_clock::now() >= deadline) {
        std::fprintf(stderr, "\n[WATCHDOG] Test run exceeded %ldms; aborting.\n", watchdog_ms);
        std::fflush(stderr);
        std::abort();
      }
      std::this_thread::sleep_for(50ms);
    }
  });

  int rc = Test::Suite::Main();
  watchdog.request_stop();
  return rc;
}
