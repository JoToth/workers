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
#include <vector>

#ifdef WORKERS_USE_BOOST_MP
  #include <boost/multiprecision/cpp_dec_float.hpp>
  using Real = boost::multiprecision::cpp_dec_float_50;
#else
  using Real = long double;
#endif

int main() {
  using namespace Workers::Worker;

  constexpr std::size_t VIRTUAL_WORKERS = 10'000;
  constexpr std::uint64_t TERMS_PER_WORKER = 50'000; // enough for long double; mp can go higher
  constexpr std::uint64_t CHUNK = 1000;

  ThreadPool pool(ThreadPoolOptions{});

  // e = sum_{n>=0} 1/n!
  // We'll distribute terms by striding: n = wid, wid+VIRTUAL_WORKERS, ...
  std::vector<Real> partial(VIRTUAL_WORKERS);
  std::atomic<std::size_t> done{0};

  for (std::size_t wid = 0; wid < VIRTUAL_WORKERS; ++wid) {
    pool.submit([&, wid] {
      Real acc = 0;

      // We need factorial for strided terms; do it incrementally per term.
      // For n huge, 1/n! underflows quickly in long double; still fine for demo.
      for (std::uint64_t base = 0; base < TERMS_PER_WORKER; base += CHUNK) {
        const std::uint64_t end = std::min<std::uint64_t>(TERMS_PER_WORKER, base + CHUNK);
        for (std::uint64_t i = base; i < end; ++i) {
          const std::uint64_t n = wid + i * VIRTUAL_WORKERS;

          // compute 1/n! incrementally from scratch for simplicity (example)
          Real inv_fact = 1;
          for (std::uint64_t k = 2; k <= n; ++k) inv_fact /= Real(k);

          acc += inv_fact;
        }
          std::cout<< wid << ": " << acc<< std::endl;
      }

      partial[wid] = acc;
      done.fetch_add(1, std::memory_order_release);
    });
  }

  while (done.load(std::memory_order_acquire) != VIRTUAL_WORKERS) {
    std::this_thread::yield();
  }

  Real e = 0;
  for (auto &x : partial) e += x;

  const long double e_ref = std::expl(1.0L);
  const long double e_val = (long double)e;
  const long double err = std::fabsl(e_val - e_ref);

  std::cout << "e ~= " << (long double)e << "\n";
  std::cout << "e_calc = " << e << "\n";
  std::cout << "err = " << err << "\n";
  return (err < 1e-6L) ? 0 : 1;
}