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

#include "Workers/multinode/connectors.hpp"
#include "Workers/multinode/registry.hpp"

namespace Workers::Multinode {

struct InprocLink {}; // opaque stub

std::shared_ptr<InprocLink> make_inproc_link() { return nullptr; }

ConnectorPtr make_inproc(std::shared_ptr<InprocLink>, const InprocOptions&) noexcept { return nullptr; }
ConnectorPtr make_inproc(InprocLinkPtr, const InprocOptions&, const ThreadOptions&) noexcept { return nullptr; }
ConnectorPtr make_inproc(InprocLinkPtr, const InprocOptions&, const ThreadOptions&, const PoolHandle&) noexcept { return nullptr; }
ConnectorPtr make_tcp(const TcpOptions&) noexcept { return nullptr; }
ConnectorPtr make_tcp(const TcpOptions&, const ThreadOptions&) noexcept { return nullptr; }
ConnectorPtr make_tcp(const TcpOptions&, const ThreadOptions&, const PoolHandle&) noexcept { return nullptr; }
ConnectorPtr make_mqtt(const MqttOptions&) noexcept { return nullptr; }
ConnectorPtr make_mqtt(const MqttOptions&, const ThreadOptions&) noexcept { return nullptr; }
ConnectorPtr make_mqtt(const MqttOptions&, const ThreadOptions&, const PoolHandle&) noexcept { return nullptr; }
ConnectorPtr make_mqtt(const MqttOptions&, const MqttSecurityOptions&) noexcept { return nullptr; }
ConnectorPtr make_mqtt(const MqttOptions&, const MqttSecurityOptions&, const ThreadOptions&) noexcept { return nullptr; }
ConnectorPtr make_mqtt(const MqttOptions&, const MqttSecurityOptions&, const ThreadOptions&, const PoolHandle&) noexcept { return nullptr; }

void register_builtin_connectors(Registry&) {}

} // namespace Workers::Multinode
