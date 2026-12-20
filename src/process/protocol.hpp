#pragma once
#include <Workers/process/process_worker.hpp>
#include <chrono>
#include <cstdint>

namespace Workers::process::detail {
inline constexpr std::uint16_t version = 1;
inline constexpr std::size_t header_size = 16;
inline constexpr char oversized_frame_diagnostic[] = "received oversized frame";
enum class Type : std::uint16_t { ready = 1, request = 2, response = 3, shutdown = 4, cancel = 5 };
inline constexpr std::byte cooperative_ready{1};
struct Frame { Type type; std::uint64_t id; ByteBuffer payload; };
[[nodiscard]] Status write_frame(int fd, const Frame& frame, std::chrono::steady_clock::time_point deadline);
[[nodiscard]] Status read_frame(int fd, Frame& frame, std::size_t max_payload, std::chrono::steady_clock::time_point deadline);
// Internal receiver hook, called between bounded poll/read iterations, even
// during continuous progress. The receiver may rate-limit its observation.
// Returning false ends the read; partial frame bytes are otherwise preserved.
using ProgressProbe = bool (*)(void*) noexcept;
[[nodiscard]] Status read_frame(int fd, Frame& frame, std::size_t max_payload,
                                std::chrono::steady_clock::time_point deadline,
                                ProgressProbe progress_probe, void* context);
} // namespace Workers::process::detail
