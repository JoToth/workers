// Build only against the actual installed package. The probe never constructs
// Workers objects or starts any services. Preserve its DWARF and GCC class
// dump as raw member/base/vtable evidence, not a cross-toolchain ABI promise.
#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include <Workers/multinode/factory.hpp>
#include <Workers/multinode/registry.hpp>
#include <Workers/queue/mpmc_queue.hpp>
#include <Workers/runtime/real_backend_integration.hpp>
#include <Workers/runtime/message_admission.hpp>
#include <Workers/runtime/multinode_message_admission.hpp>
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include <Workers/process/configured_process_worker.hpp>
#include <Workers/process/cooperative_process_worker.hpp>
#include <Workers/process/policy_process_worker.hpp>
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include <Workers/runtime/native_cgroup_owner_launch.hpp>
#include <Workers/runtime/native_cgroup_owner_socket.hpp>
#include <Workers/runtime/native_cgroup_owner_server.hpp>
#include <Workers/runtime/process_message_admission.hpp>
#include <Workers/runtime/process_pool_admission.hpp>
#include <Workers/runtime/process_pool_domain_lifecycle.hpp>
#include <Workers/runtime/process_pool_supervisor.hpp>
#endif
#if WORKERS_ENABLE_TLS
#include <Workers/runtime/tls_authenticated_channel.hpp>
#endif
#include <iostream>
#include <string_view>
#include <type_traits>
static_assert(WORKERS_ENABLE_PROCESS_RUNTIME == EXPECT_PROCESS);
static_assert(WORKERS_ENABLE_TLS == EXPECT_TLS);
static_assert(WORKERS_ENABLE_MQTT == EXPECT_MQTT);
template<class T> void describe(const char* name) {
    std::cout << name << '\t' << sizeof(T) << '\t' << alignof(T) << '\t'
              << std::is_standard_layout_v<T> << '\t' << std::is_polymorphic_v<T>
              << '\t' << std::is_trivially_copyable_v<T> << '\n';
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--metadata") {
        std::cout << "cplusplus=" << __cplusplus << '\n'
                  << "gxx_abi_version=" << __GXX_ABI_VERSION << '\n'
                  << "glibcxx=" << __GLIBCXX__ << '\n'
                  << "glibcxx_cxx11_abi=" << _GLIBCXX_USE_CXX11_ABI << '\n'
                  << "pointer_bytes=" << sizeof(void*) << '\n';
        return std::cout.good() ? 0 : 1;
    }
    if (argc != 1) return 2;
    std::cout << "type\tsize\talignment\tstandard_layout\tpolymorphic\ttrivially_copyable\n";
#define ABI_CORE(T) describe<T>(#T);
#if WORKERS_ENABLE_PROCESS_RUNTIME
#define ABI_PROCESS(T) ABI_CORE(T)
#else
#define ABI_PROCESS(T)
#endif
#if WORKERS_ENABLE_TLS
#define ABI_TLS(T) ABI_CORE(T)
#else
#define ABI_TLS(T)
#endif
#include "abi_layout_types.inc"
    return std::cout.good() ? 0 : 1;
}
