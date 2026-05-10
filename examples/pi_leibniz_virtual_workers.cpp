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
#include <atomic>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <chrono>
#include <vector>

// If you want real "dynamic precision", use Boost.Multiprecision (header-only).
// Fallback below uses long double.
#ifdef WORKERS_USE_BOOST_MP
  #include <boost/multiprecision/cpp_dec_float.hpp>

  #include <boost/multiprecision/cpp_dec_float.hpp>
  #include <boost/math/constants/constants.hpp>
  using Real = boost::multiprecision::cpp_dec_float_100;
  #define PI_REF boost::math::constants::pi<Real>()
#else
  using Real = long double;
  #define PI_REF std::acos((long double)-1.0L)
#endif

int main() {
  using namespace Workers::Worker;

  constexpr std::size_t VIRTUAL_WORKERS = 100'000;
  constexpr std::uint64_t ITERS_PER_WORKER = 1'000'000;
  constexpr std::uint64_t CHUNK = 100'000;

  ThreadPool pool(ThreadPoolOptions{});

  std::vector<Real> partial(VIRTUAL_WORKERS);
  std::atomic<std::size_t> done{0};
  std::mutex cout_mu;
  #ifdef WORKERS_USE_BOOST_MP
  std::cout << "[pi] Boost.Multiprecision enabled\n";
  #else
  std::cout << "[pi] using long double\n";
  #endif
  auto last = std::chrono::steady_clock::now();

  // Each "virtual worker" computes its own slice of Leibniz series:
  // pi = 4 * sum_{k>=0} (-1)^k / (2k+1)
  for (std::size_t wid = 0; wid < VIRTUAL_WORKERS; ++wid) {
    pool.submit([&, wid] {
      Real acc = 0;
      // distribute work: each virtual worker gets strided indices
      // k = wid, wid+VIRTUAL_WORKERS, ...
      for (std::uint64_t base = 0; base < ITERS_PER_WORKER; base += CHUNK) {
        const std::uint64_t end = std::min<std::uint64_t>(ITERS_PER_WORKER, base + CHUNK);
        for (std::uint64_t i = base; i < end; ++i) {
          const std::uint64_t k = wid + i * VIRTUAL_WORKERS;
          const Real term = Real(1) / Real(2 * k + 1);
          acc += (k & 1) ? -term : term;
        }
      }
      partial[wid] = acc;
      done.fetch_add(1, std::memory_order_release);
    });
  }

  // Wait (cheap spin; examples only)
  while (done.load(std::memory_order_acquire) != VIRTUAL_WORKERS) {
    const auto d = done.load(std::memory_order_acquire);
    const auto now = std::chrono::steady_clock::now();
    if (now - last > std::chrono::milliseconds(500)) {
      last = now;
      std::lock_guard lk(cout_mu);
      std::cout << "[pi] progress: " << d << "/" << VIRTUAL_WORKERS << "\r" << std::flush;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  {
    std::lock_guard lk(cout_mu);
    std::cout << "[pi] progress: " << VIRTUAL_WORKERS << "/" << VIRTUAL_WORKERS << "\n";
  }

  Real sum = 0;
  for (auto &x : partial) sum += x;
  const Real pi = Real(4) * sum;

  // Validate vs acos(-1)
  const Real pi_ref = PI_REF;

  Real err = pi - pi_ref;

  std::cout << "pi = "<< std::setprecision(80) << pi << "\n";
  std::cout << "err = " << std::setprecision(80) << err << "\n";
  return (err < 1e-6L) ? 0 : 1; // Leibniz is slow; keep tolerance realistic
}