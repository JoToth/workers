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

#pragma once
// Minimal embedded subset of CppTest-style API.
// Provides: Test::Suite, TEST_ADD, TEST_ASSERT, and Test::Suite::Main().
// This is intended for portable/offline builds.

#include <exception>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace Test {

class Failure : public std::exception {
public:
  Failure(std::string msg) : msg_(std::move(msg)) {}
  const char* what() const noexcept override { return msg_.c_str(); }
private:
  std::string msg_;
};

class Suite {
public:
  Suite() { registry().push_back(this); }
  virtual ~Suite() = default;

  static int Main() {
    int failed = 0;
    int passed = 0;

    for (Suite* s : registry()) {
      for (auto& tc : s->tests_) {
        std::cerr << "[RUN ] " << tc.name << "\n";
        try {
          tc.fn();
          ++passed;
          std::cerr << "[OK  ] " << tc.name << "\n";
        } catch (const Failure& e) {
          ++failed;
          std::cerr << "[FAIL] " << tc.name << ": " << e.what() << "\n";
        } catch (const std::exception& e) {
          ++failed;
          std::cerr << "[FAIL] " << tc.name << ": std::exception: " << e.what() << "\n";
        } catch (...) {
          ++failed;
          std::cerr << "[FAIL] " << tc.name << ": unknown exception\n";
        }
      }
    }

    std::cerr << "[TESTS] passed=" << passed << " failed=" << failed << "\n";
    return failed == 0 ? 0 : 1;
  }

protected:
  template <class T>
  void add(const char* name, void (T::*method)()) {
    T* self = static_cast<T*>(this);
    tests_.push_back(TestCase{
      std::string(name),
      [self, method]() { (self->*method)(); }
    });
  }

private:
  struct TestCase {
    std::string name;
    std::function<void()> fn;
  };

  static std::vector<Suite*>& registry() {
    static std::vector<Suite*> r;
    return r;
  }

  std::vector<TestCase> tests_;
};

} // namespace Test

#define TEST_ADD(method) this->add(#method, &std::remove_reference_t<decltype(*this)>::method)

#define TEST_ASSERT(expr) \
  do { \
    if (!(expr)) throw Test::Failure(std::string("Assertion failed: ") + #expr); \
  } while (0)

