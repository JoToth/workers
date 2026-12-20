#pragma once

#include <Workers/process/process_pool.hpp>
#include <Workers/runtime/domain_tree.hpp>

#include <mutex>

namespace Workers::runtime {

// A non-owning in-process authorization facade. This grants no Linux kernel
// isolation and does not make direct ProcessPool::start() uncallable by trusted
// host code. Bound-facade admission and ProcessPoolDomainLifecycle teardown
// serialize through admission_mutex_; other independent facades/direct calls
// remain outside this lifecycle boundary.
class ProcessPoolAdmission final {
public:
    ProcessPoolAdmission(DomainTree& tree, DomainHandle domain, WorkerHandle worker,
                         process::ProcessPool& pool) noexcept;

    [[nodiscard]] process::Status start();
    // Permanently close this admission gate. Serialization with start() waits
    // for any in-flight spawn to complete before teardown can reap the pool.
    void revoke();
    // Structural binding check for a coordinating ancestor subtree. Liveness
    // is checked on admission by DomainTree::can_spawn_process().
    [[nodiscard]] bool belongs_to_subtree(const DomainTree& tree, DomainHandle subtree) const;

private:
    DomainTree& tree_;
    DomainHandle domain_;
    WorkerHandle worker_;
    process::ProcessPool& pool_;
    std::mutex admission_mutex_;
    bool revoked_{false};
};

} // namespace Workers::runtime
