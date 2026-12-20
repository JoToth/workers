#include <Workers/runtime/supervisor.hpp>
#include <Workers/runtime/message_admission.hpp>
#include <Workers/runtime/multinode_message_admission.hpp>
#if WORKERS_ENABLE_TLS
#include <Workers/runtime/tls_authenticated_channel.hpp>
#endif
static_assert(WORKERS_ENABLE_TLS == EXPECT_TLS);
int main() {
    Workers::runtime::Supervisor supervisor;
    if (!supervisor.domain_state(supervisor.root())) return 1;
    Workers::runtime::DomainTree tree;
    Workers::runtime::MessageAdmissionQueue queue(tree);
    if (queue.try_dispatch([](const auto&, const auto&) {}) != Workers::runtime::QueueDispatchResult::empty) return 2;
#if WORKERS_ENABLE_TLS
    if (Workers::runtime::TlsAuthenticatedChannel::authenticate(-1, Workers::runtime::TlsChannelRole::client, {})) return 3;
#endif
    return 0;
}
