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

#include <catch2/catch_test_macros.hpp>
#include <Workers/worker/affinity.hpp>

using namespace Workers::Worker;

class AffinitySuite {
public:

  void cpu_count_positive() {
    REQUIRE(logical_cpu_count() >= 1);
  }

  void pin_out_of_range_fails_or_noop() {
    // If the platform supports affinity, pinning to an absurd CPU should fail.
    // On unsupported platforms, pin returns false as a no-op.
    const auto ok = pin_this_thread_to_cpu(999999);
    REQUIRE(ok == false);
  }
};


TEST_CASE_METHOD(AffinitySuite, "AffinitySuite::cpu_count_positive", "[workers][legacy-migrated]") { cpu_count_positive(); }
TEST_CASE_METHOD(AffinitySuite, "AffinitySuite::pin_out_of_range_fails_or_noop", "[workers][legacy-migrated]") { pin_out_of_range_fails_or_noop(); }

#if defined(__linux__)
TEST_CASE("Linux CPU affinity attempts a valid CPU pin", "[workers][coverage][affinity]") {
  // Containers may disallow CPU 0; the request is best-effort, not guaranteed.
  REQUIRE(logical_cpu_count() >= 1);
  const bool pinned = pin_this_thread_to_cpu(0);
  (void)pinned;
}
#endif
