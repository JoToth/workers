#pragma once
#include <cerrno>
#include <cstddef>
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#include <vector>

namespace Workers::process::detail {
// Internal one-shot barrier. An atomic write of <= PIPE_BUF permits is the
// only release; EOF is cancellation. Parent keeps its read end until write.
class BodyStartGate final {
public:
    BodyStartGate() = default;
    BodyStartGate(const BodyStartGate&) = delete;
    BodyStartGate& operator=(const BodyStartGate&) = delete;
    ~BodyStartGate() { cancel(); }
    bool prepare(std::size_t count) {
        if (!count || count > PIPE_BUF || sender_ >= 0 || receiver_ >= 0) return false;
        permits_.assign(count, 'R');
        int pair[2];
        if (::pipe2(pair, O_CLOEXEC) != 0) return false;
        receiver_=pair[0]; sender_=pair[1]; return true;
    }
    bool release() noexcept {
        if (sender_ < 0 || receiver_ < 0) return false;
        ssize_t n;
        do { n=::write(sender_, permits_.data(), permits_.size()); } while (n<0 && errno==EINTR);
        cancel();
        return n==static_cast<ssize_t>(permits_.size());
    }
    bool await_release() noexcept {
        close(sender_);
        char permit{}; ssize_t n;
        do { n=::read(receiver_, &permit, 1); } while (n<0 && errno==EINTR);
        close(receiver_);
        return n==1 && permit=='R';
    }
    void cancel() noexcept { close(sender_); close(receiver_); }
private:
    static void close(int& fd) noexcept { if (fd>=0) ::close(fd); fd=-1; }
    int sender_{-1}, receiver_{-1};
    std::vector<char> permits_;
};
} // namespace Workers::process::detail
