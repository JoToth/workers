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
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include "Workers/export.hpp"
#include "Workers/multinode/connector.hpp"
#include "Workers/multinode/factory.hpp"

namespace Workers::Multinode {

class WORKERS_API Registry {
public:
  Registry() = default;

  template <class OptionsT>
  void add(std::unique_ptr<ConnectorFactory<OptionsT>> f) {
    // std::function requires a copyable target; capture a shared_ptr.
    auto sf = std::shared_ptr<ConnectorFactory<OptionsT>>(std::move(f));
    auto key = sf->scheme();
    creators_[key] = [sf](const void* opt) -> ConnectorPtr {
      return sf->create(*static_cast<const OptionsT*>(opt));
    };
  }

  template <class OptionsT>
  ConnectorPtr create(const std::string& scheme, const OptionsT& opt) const noexcept {
    auto it = creators_.find(scheme);
    if (it == creators_.end()) return nullptr;
    return it->second(static_cast<const void*>(&opt));
  }

  bool has(const std::string& scheme) const {
    return creators_.find(scheme) != creators_.end();
  }

private:
  std::unordered_map<std::string, std::function<ConnectorPtr(const void*)>> creators_;
};

// Adds built-in factories that are compiled in (depending on CMake options).
WORKERS_API void register_builtin_connectors(Registry& r);

} // namespace Workers::Multinode
