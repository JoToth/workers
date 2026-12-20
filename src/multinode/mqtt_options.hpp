#pragma once
#include <Workers/multinode/options.hpp>
#include <charconv>
#include <optional>
#include <string_view>

namespace Workers::Multinode::mqtt_detail {
struct Endpoint {
    std::string host;
    int port;
    bool tls;
};
inline bool has_nul(std::string_view s) { return s.find('\0') != s.npos; }
inline std::optional<Endpoint> endpoint(std::string_view uri) {
    bool tls = false;
    if (uri.starts_with("mqtt://")) uri.remove_prefix(7);
    else if (uri.starts_with("tcp://")) uri.remove_prefix(6);
    else if (uri.starts_with("mqtts://")) { uri.remove_prefix(8); tls = true; }
    else if (uri.starts_with("ssl://")) { uri.remove_prefix(6); tls = true; }
    else return {};
    if (uri.empty() || has_nul(uri) || uri.find_first_of("/?#@ \t\r\n") != uri.npos) return {};
    std::string_view host, port;
    bool explicit_port = false;
    if (uri.front() == '[') {
        const auto end = uri.find(']');
        if (end == uri.npos) return {};
        host = uri.substr(1, end - 1);
        uri.remove_prefix(end + 1);
        if (!uri.empty()) {
            if (uri.front() != ':') return {};
            explicit_port = true; port = uri.substr(1);
        }
    } else {
        const auto colon = uri.find(':');
        host = uri.substr(0, colon);
        if (colon != uri.npos) { explicit_port = true; port = uri.substr(colon + 1); }
    }
    if (host.empty() || host.find_first_of("[]") != host.npos) return {};
    int number = tls ? 8883 : 1883;
    if (explicit_port) {
        if (port.empty()) return {};
        auto result = std::from_chars(port.data(), port.data() + port.size(), number);
        if (result.ec != std::errc{} || result.ptr != port.data() + port.size() || number < 1 || number > 65535) return {};
    }
    return Endpoint{std::string(host), number, tls};
}
inline bool valid(const MqttOptions& opt, const MqttSecurityOptions& security, const Endpoint& ep) {
    if (opt.qos < 0 || opt.qos > 2 || has_nul(opt.client_id) || (!opt.clean_session && opt.client_id.empty())) return false;
    for (const auto& topic : opt.subscribe_topics)
        if (topic.empty() || topic.size() > 65535 || has_nul(topic)) return false;
    for (const auto* field : {&security.username, &security.password, &security.ca_file, &security.ca_path,
                             &security.certificate_file, &security.private_key_file})
        if (has_nul(*field)) return false;
    if (security.username.empty() && !security.password.empty()) return false;
    if (security.certificate_file.empty() != security.private_key_file.empty()) return false;
    if (ep.tls) return !security.ca_file.empty() || !security.ca_path.empty();
    return security.ca_file.empty() && security.ca_path.empty() && security.certificate_file.empty() && security.private_key_file.empty();
}
} // namespace Workers::Multinode::mqtt_detail
