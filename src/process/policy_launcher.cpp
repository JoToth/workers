// Trusted single-purpose Linux exec helper. No target environment or application
// extension is loaded until after all requested setup has succeeded.
#include "policy_launch.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>
#ifdef WORKERS_POLICY_LAUNCHER_COVERAGE
# if defined(__clang__)
extern "C" void __gcov_dump();
extern "C" void __gcov_reset();
# else
// GCC libgcov wrapper: flush before exec; reset counters if exec fails.
extern "C" int __gcov_execve(const char*, char* const[], char* const[]);
# endif
#endif
using namespace Workers::process;
using namespace Workers::process::detail;
namespace {
using Clock = std::chrono::steady_clock;
constexpr int channel = 3;
bool number(std::string_view text, std::uint64_t& value) {
    if (text.empty() || (text.size() > 1 && text.front() == '0')) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
struct Config {
    std::array<std::optional<rlim_t>,4> limits;
    bool no_new_privileges{false};
    std::vector<char*> argv, env;
};
bool parse(Frame& frame, Config& config) {
    if (frame.type != Type::request || frame.id != 0 || frame.payload.empty() || frame.payload.back() != std::byte{0}) return false;
    std::vector<std::string_view> entries;
    auto* bytes = reinterpret_cast<char*>(frame.payload.data());
    std::size_t start = 0;
    for (std::size_t i = 0; i < frame.payload.size(); ++i) {
        if (bytes[i] != '\0') continue;
        if (entries.size() == policy_entry_limit + 8) return false;
        entries.emplace_back(bytes + start, i - start);
        start = i + 1;
    }
    if (entries.size() < 9 || entries[0] != policy_version) return false;
    for (std::size_t i = 0; i < config.limits.size(); ++i) {
        if (entries[i+1] == "-") continue;
        std::uint64_t value{};
        if (!number(entries[i+1], value) || value >= static_cast<std::uint64_t>(RLIM_INFINITY) || value > static_cast<std::uint64_t>(std::numeric_limits<rlim_t>::max())) return false;
        config.limits[i] = static_cast<rlim_t>(value);
    }
    if ((config.limits[0] && *config.limits[0] < 4) || (config.limits[1] && *config.limits[1] == 0) || (config.limits[2] && *config.limits[2] == 0)) return false;
    if (entries[5] != "0" && entries[5] != "1") return false;
    config.no_new_privileges = entries[5] == "1";
    std::uint64_t argc{}, envc{};
    if (!number(entries[6], argc) || !number(entries[7], envc) || argc == 0 || argc > policy_entry_limit || envc > policy_entry_limit || argc + envc > policy_entry_limit ||
        entries.size() != 8 + argc + envc || entries[8].empty() || entries[8].front() != '/') return false;
    for (std::size_t i = 8; i < 8 + argc; ++i) config.argv.push_back(const_cast<char*>(entries[i].data()));
    config.argv.push_back(nullptr);
    for (std::size_t i = 8 + argc; i < entries.size(); ++i) {
        const auto equal = entries[i].find('=');
        if (equal == std::string_view::npos || equal == 0) return false;
        config.env.push_back(const_cast<char*>(entries[i].data()));
    }
    config.env.push_back(nullptr);
    return true;
}
bool apply(const Config& config) {
    constexpr int resources[]{RLIMIT_NOFILE, RLIMIT_CPU, RLIMIT_AS, RLIMIT_CORE};
    // Never raise either inherited soft or hard limits.
    for (std::size_t i = 0; i < config.limits.size(); ++i) {
        if (!config.limits[i]) continue;
        rlimit limit{};
        if (::getrlimit(resources[i], &limit) != 0) return false;
        limit.rlim_max = std::min(limit.rlim_max, *config.limits[i]);
        limit.rlim_cur = std::min(limit.rlim_cur, limit.rlim_max);
        if (::setrlimit(resources[i], &limit) != 0) return false;
    }
    return !config.no_new_privileges || ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0;
}
}
int main(int argc, char**) {
    const auto deadline = Clock::now() + std::chrono::hours(24);
    try {
        Frame configuration{};
        Config config;
        if (argc != 1 || !read_frame(channel, configuration, policy_config_limit, deadline) || !parse(configuration, config) || !apply(config)) {
            (void)write_frame(channel, {Type::response, 0, {std::byte{1}}}, deadline);
            return 1;
        }
        if (!write_frame(channel, {Type::response, 0, {}}, deadline)) return 2;
#if defined(WORKERS_POLICY_LAUNCHER_COVERAGE) && defined(__clang__)
        __gcov_dump();
        __gcov_reset();
        ::execve(config.argv.front(), config.argv.data(), config.env.data());
#elif defined(WORKERS_POLICY_LAUNCHER_COVERAGE)
        ::__gcov_execve(config.argv.front(), config.argv.data(), config.env.data());
#else
        ::execve(config.argv.front(), config.argv.data(), config.env.data());
#endif
        return 3;
    } catch (...) {
        return 4; // no target execution; parent observes closure and collects us
    }
}
