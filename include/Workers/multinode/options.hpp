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
#include <cstdint>
#include <string>
#include <vector>

namespace Workers::Multinode {

/** @brief Options for in-process connector. */
struct InprocOptions {
  std::string id;
  /**
   * @brief Inproc endpoint selector.
   *
   * For a connected pair, use endpoint 0 on one side and endpoint 1 on the other.
   */
  int endpoint = 0;
};

/** @brief Options for TCP connector. */
struct TcpOptions {
  std::string id;
  std::string connect_host;
  std::uint16_t connect_port = 0;
  std::uint16_t listen_port = 0;
};

/** @brief Options for MQTT 3.1.1 connector. */
struct MqttOptions {
  std::string id;
  std::string broker_uri;
  std::string client_id;
  std::vector<std::string> subscribe_topics;
  int qos = 0;
  bool clean_session = true;
};

/** Optional MQTT authentication and TLS trust material. Kept separate to
 * preserve the original MqttOptions binary layout. TLS is selected by mqtts://
 * or ssl://; an explicit CA file or directory is required. */
struct MqttSecurityOptions {
  std::string username;
  std::string password;
  std::string ca_file;
  std::string ca_path;
  std::string certificate_file;
  std::string private_key_file;
};

} // namespace Workers::Multinode
