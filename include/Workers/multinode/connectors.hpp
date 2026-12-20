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
#include "Workers/export.hpp"
#include "Workers/multinode/connector.hpp"
#include "Workers/multinode/options.hpp"

#include <memory>

#ifndef WORKERS_ENABLE_MULTINODE
#define WORKERS_ENABLE_MULTINODE 0
#endif
#ifndef WORKERS_ENABLE_TCP
#define WORKERS_ENABLE_TCP 0
#endif
#ifndef WORKERS_ENABLE_MQTT
#define WORKERS_ENABLE_MQTT 0
#endif

namespace Workers { struct ThreadOptions; class PoolHandle; }

namespace Workers::Multinode {

// Forward-declared link type for in-process connectors.
struct InprocLink;
using InprocLinkPtr = std::shared_ptr<InprocLink>;

/**
 * @brief Create a shared in-process link for connecting two endpoints.
 */
WORKERS_API InprocLinkPtr make_inproc_link();

/**
 * @brief Create an in-process connector bound to a shared link.
 * @return nullptr if multinode is disabled.
 */
WORKERS_API ConnectorPtr make_inproc(InprocLinkPtr link, const InprocOptions& opt) noexcept;
// Opt-in managed receive thread; the original factory remains unchanged.
WORKERS_API ConnectorPtr make_inproc(InprocLinkPtr link, const InprocOptions& opt, const ThreadOptions& thread) noexcept;
WORKERS_API ConnectorPtr make_inproc(InprocLinkPtr link, const InprocOptions& opt, const ThreadOptions& thread, const PoolHandle& pool) noexcept;

/**
 * @brief Create a TCP connector.
 * @return nullptr if TCP is compiled out or multinode is disabled.
 */
WORKERS_API ConnectorPtr make_tcp(const TcpOptions& opt) noexcept;
// Opt-in managed I/O thread; a pool-owned connector does not consume a task lane.
WORKERS_API ConnectorPtr make_tcp(const TcpOptions& opt, const ThreadOptions& thread) noexcept;
WORKERS_API ConnectorPtr make_tcp(const TcpOptions& opt, const ThreadOptions& thread, const PoolHandle& pool) noexcept;

/**
 * @brief Create an MQTT connector.
 * @return nullptr if MQTT is compiled out or multinode is disabled.
 */
WORKERS_API ConnectorPtr make_mqtt(const MqttOptions& opt) noexcept;
// Managed network loop; the pool overload owns a thread, not a task lane.
WORKERS_API ConnectorPtr make_mqtt(const MqttOptions&, const ThreadOptions&) noexcept;
WORKERS_API ConnectorPtr make_mqtt(const MqttOptions&, const ThreadOptions&, const PoolHandle&) noexcept;
WORKERS_API ConnectorPtr make_mqtt(const MqttOptions&, const MqttSecurityOptions&) noexcept;
WORKERS_API ConnectorPtr make_mqtt(const MqttOptions&, const MqttSecurityOptions&, const ThreadOptions&) noexcept;
WORKERS_API ConnectorPtr make_mqtt(const MqttOptions&, const MqttSecurityOptions&, const ThreadOptions&, const PoolHandle&) noexcept;

} // namespace Workers::Multinode
