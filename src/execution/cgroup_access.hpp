#pragma once
#include <Workers/execution/types.hpp>
#if WORKERS_ENABLE_PROCESS_RUNTIME
namespace Workers::process::detail { class BodyCgroup; }
#endif
namespace Workers::execution::detail {
struct CgroupUse;
struct CgroupAccess {
    static Result<std::shared_ptr<CgroupUse>> reserve(const CgroupHandle&);
    static Status validate_target(const CgroupHandle&, Placement);
#if WORKERS_ENABLE_PROCESS_RUNTIME
    static Status prepare(const CgroupHandle&, process::detail::BodyCgroup&, std::size_t count);
    static Status prepare_threads(const CgroupHandle&, process::detail::BodyCgroup&, std::size_t count);
#endif
};
}
