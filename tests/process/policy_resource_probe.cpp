// Independent, unsanitized kernel observation child for the TSan RLIMIT_AS test.
// The production parent and launcher remain instrumented.
#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <chrono>
#include <cstdint>
#include <sys/resource.h>
using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
bool within_limit(int resource, std::uint64_t maximum) {
    rlimit current{};
    return ::getrlimit(resource, &current) == 0 && current.rlim_cur <= maximum && current.rlim_max <= maximum;
}
}
int main() {
    if (!within_limit(RLIMIT_CPU, 120) || !within_limit(RLIMIT_AS, 512ULL * 1024 * 1024) || !within_limit(RLIMIT_CORE, 0)) return 30;
    LegacyRequestReplyPeer channel;
    if (!channel.start(ChildMode::basic, LegacyRequestReplyPeer::Deadline::clock::now() + 5s)) return 27;
    const auto event = channel.receive(LegacyRequestReplyPeer::Deadline::clock::now() + 5s);
    return event.status && event.kind == ChildEventKind::shutdown ? 0 : 28;
}
