#pragma once
#include <algorithm>
#include <iterator>
#include <charconv>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <sched.h>
#include <unistd.h>
#include <cerrno>

namespace Workers::runtime::detail {
using CpuList = std::vector<std::size_t>;
inline bool valid_cpu_list(const CpuList& cpus) {
    auto sorted = cpus;
    std::sort(sorted.begin(), sorted.end());
    return (sorted.empty() || sorted.back() < CPU_SETSIZE) &&
        std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end();
}
inline std::optional<CpuList> parse_cpu_list(std::string_view text) {
    if (!text.empty() && text.back() == '\n') text.remove_suffix(1);
    CpuList cpus;
    if (text.empty()) return cpus;
    while (!text.empty()) {
        const auto comma = text.find(',');
        const auto token = text.substr(0, comma);
        const auto dash = token.find('-');
        auto number = [](std::string_view s, std::size_t& out) {
            if (s.empty()) return false;
            const auto r = std::from_chars(s.data(), s.data()+s.size(), out);
            return r.ec == std::errc{} && r.ptr == s.data()+s.size() && out < CPU_SETSIZE;
        };
        std::size_t first{}, last{};
        if (!number(token.substr(0,dash), first)) return std::nullopt;
        last=first;
        if (dash != std::string_view::npos && (!number(token.substr(dash+1), last) || last < first)) return std::nullopt;
        for (auto cpu=first; cpu<=last; ++cpu) cpus.push_back(cpu);
        if (comma == std::string_view::npos) break;
        text.remove_prefix(comma+1);
        if (text.empty()) return std::nullopt;
    }
    if (!valid_cpu_list(cpus)) return std::nullopt;
    std::sort(cpus.begin(), cpus.end());
    return cpus;
}
inline std::optional<CpuList> read_cpu_list(int fd) {
    if (fd < 0) return std::nullopt;
    std::string text; char buffer[1024];
    for (;;) {
        ssize_t n;
        do { n=::read(fd,buffer,sizeof(buffer)); } while (n<0 && errno==EINTR);
        if (n<0 || text.size()+static_cast<std::size_t>(n)>16384) return std::nullopt;
        if (!n) break;
        text.append(buffer,static_cast<std::size_t>(n));
    }
    if (text.empty() || text.back()!='\n') return std::nullopt;
    return parse_cpu_list(text);
}
inline std::string format_cpu_list(const CpuList& cpus) {
    std::string text;
    for (auto cpu : cpus) { if (!text.empty()) text+=','; text+=std::to_string(cpu); }
    return text;
}
inline CpuList intersect_cpu_lists(CpuList requested, const CpuList& allowed) {
    std::sort(requested.begin(),requested.end());
    CpuList result;
    std::set_intersection(requested.begin(),requested.end(),allowed.begin(),allowed.end(),std::back_inserter(result));
    return result;
}
}
