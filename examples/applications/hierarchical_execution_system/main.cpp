#include <Workers/runtime/domain_tree.hpp>
#include <Workers/runtime/supervisor.hpp>
#include <Workers/runtime/execution_bindings.hpp>
#include <algorithm>
#include <array>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace Workers::runtime;
// Checks remain active in Release, unlike assert().
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
template<class T> T checked(std::optional<T> value, const char* message) {
    require(value.has_value(), message);
    return *value;
}
constexpr auto branching = CapabilitySet::of({Capability::create_domain, Capability::filesystem_read});
constexpr auto leaf = CapabilitySet::of({Capability::filesystem_read});

void baseline() {
    DomainTree tree;
    Supervisor supervisor;
    const bool live = tree.is_live(tree.root());
    const bool running = supervisor.is_domain_live(supervisor.root()) &&
        supervisor.domain_state(supervisor.root()) == DomainLifecycleState::running;
    require(live && running, "root state");
    std::cout << "tree_root_live=" << live << " supervisor_root_running=" << running << '\n';
}

void delegation() {
    DomainTree tree;
    const auto root = tree.root();
    const auto a = checked(tree.create_child(root, branching), "create A");
    const auto nested = checked(tree.create_child(a, leaf), "create A.1");
    const auto b = checked(tree.create_child(root, leaf), "create B");
    const std::array domains{a, nested, b};
    const auto created = std::count_if(domains.begin(), domains.end(), [&](auto d){ return tree.is_live(d); });
    const bool ancestry = tree.parent(a) == root && tree.parent(nested) == a && tree.parent(b) == root &&
        tree.is_ancestor(root, nested) && tree.is_ancestor(a, nested) && !tree.is_ancestor(a, b);
    require(created == 3 && ancestry, "domain ancestry");
    require(tree.effective_capabilities(a) == branching && tree.effective_capabilities(nested) == leaf &&
            tree.effective_capabilities(b) == leaf, "initial grants");
    const bool widening = !tree.create_child(a, CapabilitySet::of({Capability::filesystem_write}));
    const bool leaf_denied = !tree.create_child(nested, leaf);
    require(widening && leaf_denied, "delegation rejection");
    require(tree.revoke_capability(a, Capability::filesystem_read), "revoke A read");
    const auto reduced = CapabilitySet::of({Capability::create_domain});
    const auto empty = CapabilitySet::of({});
    const bool revoked = tree.effective_capabilities(a) == reduced && tree.effective_capabilities(nested) == empty;
    const bool sibling = tree.is_live(b) && tree.effective_capabilities(b) == leaf;
    DomainTree other;
    const auto foreign = other.root();
    const auto root_before = tree.effective_capabilities(root);
    const auto foreign_before = other.effective_capabilities(foreign);
    const bool foreign_rejected = !tree.create_child(foreign, leaf) &&
        !tree.revoke_capability(foreign, Capability::filesystem_read) && !tree.stop_subtree(foreign) &&
        !tree.effective_capabilities(foreign) && tree.effective_capabilities(root) == root_before &&
        tree.is_live(a) && tree.is_live(nested) && tree.is_live(b) && other.is_live(foreign) &&
        other.effective_capabilities(foreign) == foreign_before && tree.effective_capabilities(a) == reduced &&
        tree.effective_capabilities(nested) == empty && tree.effective_capabilities(b) == leaf;
    require(revoked && sibling && foreign_rejected, "revocation or foreign ownership");
    std::cout << "domains_created=" << created << " ancestry_verified=" << ancestry
              << " widening_denied=" << widening << " leaf_create_denied=" << leaf_denied
              << " revocation_propagated=" << revoked << " sibling_preserved=" << sibling
              << " foreign_rejected=" << foreign_rejected << '\n';
}

void resources() {
    ResourceLimits capacity;
    capacity.max_reserved_bytes = 100;
    capacity.max_reserved_processes = 2;
    DomainTree tree{capacity};
    const auto root = tree.root();
    auto a_limit = capacity;
    a_limit.max_reserved_bytes = 70;
    const auto a = checked(tree.create_child(root, branching, a_limit), "create A");
    const auto nested = checked(tree.create_child(a, leaf, a_limit), "create A.1");
    const auto b = checked(tree.create_child(root, leaf, capacity), "create B");
    require(tree.reserve_resources(nested, {70, 1}) && tree.reserve_resources(b, {30, 1}), "reserve resources");
    const auto reserved = checked(tree.resource_usage(root), "root usage");
    auto unchanged = [&] {
        return tree.resource_usage(root) == reserved && tree.resource_usage(a) == ResourceAmounts{70, 1} &&
            tree.resource_usage(nested) == ResourceAmounts{70, 1} && tree.resource_usage(b) == ResourceAmounts{30, 1};
    };
    require(reserved == ResourceAmounts{100, 2} && unchanged(), "initial accounting");
    const bool ancestor_denied = !tree.reserve_resources(b, {1, 0}) && unchanged() &&
        !tree.reserve_resources(b, {0, 1}) && unchanged();
    const bool widening = !tree.create_child(a, leaf, capacity) && unchanged();
    const bool underflow = !tree.release_resources(b, {31, 1}) && unchanged() &&
        !tree.release_resources(a, {1, 0}) && unchanged();
    require(ancestor_denied && widening && underflow, "accounting rejection");
    require(tree.stop_subtree(a), "stop A subtree");
    const auto remaining = checked(tree.resource_usage(root), "remaining root usage");
    require(remaining == ResourceAmounts{30, 1} && tree.resource_usage(b) == remaining && tree.is_live(b) &&
            reserved.processes - remaining.processes == 1, "reclaim exact subtree usage");
    const bool stale = !tree.is_live(a) && !tree.is_live(nested) && !tree.resource_usage(a) &&
        !tree.resource_usage(nested) && !tree.reserve_resources(nested, {1, 0}) &&
        !tree.release_resources(a, {1, 0}) && !tree.create_child(a, leaf) && !tree.stop_subtree(a) &&
        tree.resource_usage(root) == remaining && tree.resource_usage(b) == remaining;
    require(stale, "stale resource handles");
    std::cout << "reserved_bytes=" << reserved.bytes << " reserved_processes=" << reserved.processes
              << " ancestor_limit_denied=" << ancestor_denied << " widening_denied=" << widening
              << " underflow_denied=" << underflow << " reclaimed_bytes=" << reserved.bytes - remaining.bytes
              << " remaining_bytes=" << remaining.bytes << " remaining_processes=" << remaining.processes
              << " stale_rejected=" << stale << '\n';
}

DomainHandle start_domain(Supervisor& s, DomainHandle parent, CapabilitySet grant) {
    const auto domain = checked(s.create_domain(parent, grant), "create supervised domain");
    require(s.start_domain(domain) && s.domain_state(domain) == DomainLifecycleState::running, "start domain");
    return domain;
}
WorkerHandle start_worker(Supervisor& s, DomainHandle domain) {
    const auto worker = checked(s.attach_worker(domain), "attach worker");
    require(s.start_worker(worker) && s.worker_state(worker) == WorkerLifecycleState::running &&
            s.worker_domain(worker) == domain, "start worker");
    return worker;
}

void lifecycle() {
    Supervisor s;
    const auto a = start_domain(s, s.root(), branching);
    const auto nested = start_domain(s, a, leaf);
    const auto b = start_domain(s, s.root(), leaf);
    const auto wa = start_worker(s, a);
    const auto wn = start_worker(s, nested);
    const auto wb = start_worker(s, b);
    const auto initial = s.lifecycle_events();
    const auto count = [](const auto& events, auto kind) {
        return std::count_if(events.begin(), events.end(), [&](const auto& e){ return e.kind == kind; });
    };
    const auto domains_started = count(initial, LifecycleEventKind::domain_started);
    const auto workers_started = count(initial, LifecycleEventKind::worker_started);
    require(domains_started == 3 && workers_started == 3 && initial.size() == 6, "initial lifecycle events");
    require(s.fail_domain(a, FailureReason::execution_boundary_lost), "fail A");
    const auto events = s.lifecycle_events();
    const auto failed_domains = count(events, LifecycleEventKind::domain_failed);
    const auto failed_workers = count(events, LifecycleEventKind::worker_failed);
    require(failed_domains == 2 && failed_workers == 2 && events.size() == initial.size()+4 &&
            s.domain_state(a) == DomainLifecycleState::failed && s.domain_state(nested) == DomainLifecycleState::failed &&
            s.worker_state(wa) == WorkerLifecycleState::failed && s.worker_state(wn) == WorkerLifecycleState::failed &&
            !s.is_domain_live(a) && !s.is_domain_live(nested) && !s.is_worker_live(wa) && !s.is_worker_live(wn), "terminal states/events");
    const bool sibling = s.is_domain_live(b) && s.is_worker_live(wb) &&
        s.domain_state(b) == DomainLifecycleState::running && s.worker_state(wb) == WorkerLifecycleState::running &&
        s.worker_domain(wb) == b && s.domain_state(s.root()) == DomainLifecycleState::running;
    const auto matches = [](const LifecycleEvent& e, LifecycleEventKind k, DomainHandle d, std::optional<WorkerHandle> w) {
        return e.kind == k && e.domain == d && e.worker == w;
    };
    const auto offset = initial.size();
    const bool postorder = matches(events[offset], LifecycleEventKind::worker_failed, nested, wn) &&
        matches(events[offset+1], LifecycleEventKind::domain_failed, nested, std::nullopt) &&
        matches(events[offset+2], LifecycleEventKind::worker_failed, a, wa) &&
        matches(events[offset+3], LifecycleEventKind::domain_failed, a, std::nullopt);
    const bool terminal = !s.create_domain(a, leaf) && !s.attach_worker(nested) && !s.start_domain(a) &&
        !s.start_worker(wa) && !s.stop_domain(a) && !s.fail_domain(nested, FailureReason::execution_boundary_lost) &&
        !s.stop_worker(wn) && !s.fail_worker(wa, FailureReason::task_failed) && s.lifecycle_events().size() == events.size();
    require(sibling && postorder && terminal, "lifecycle isolation, ordering or terminal admission");
    std::cout << "domains_started=" << domains_started << " workers_started=" << workers_started
              << " failed_domains=" << failed_domains << " failed_workers=" << failed_workers
              << " sibling_preserved=" << sibling << " postorder_verified=" << postorder
              << " terminal_rejected=" << terminal << '\n';
}

void bindings() {
    Supervisor s;
    ExecutionBindings registry{s}; // destroyed before Supervisor
    const auto a = start_domain(s, s.root(), leaf);
    const auto b = start_domain(s, s.root(), leaf);
    const auto w1 = start_worker(s, a);
    const auto w2 = start_worker(s, a);
    const auto survivor = start_worker(s, b);
    const auto shared = checked(registry.create_context(a, ExecutionKind::externally_managed_process), "shared context");
    const auto independent = checked(registry.create_context(b, ExecutionKind::trusted_in_process), "sibling context");
    const bool cross = !registry.bind_worker(w1, independent) && !registry.context_of(w1) && registry.bound_workers(independent).empty();
    require(registry.bind_worker(w1, shared) && registry.bind_worker(w2, shared) && registry.bind_worker(survivor, independent), "bind workers");
    const bool duplicate = !registry.bind_worker(w1, shared) && registry.context_of(w1) == shared;
    const auto members = registry.bound_workers(shared);
    require(members.size() == 2 && std::count(members.begin(), members.end(), w1) == 1 &&
            std::count(members.begin(), members.end(), w2) == 1 && registry.context_of(w2) == shared &&
            registry.context_of(survivor) == independent && registry.context_owner(shared) == a &&
            registry.context_owner(independent) == b && registry.context_state(shared) == ExecutionState::active &&
            registry.bound_workers(independent) == std::vector<WorkerHandle>{survivor}, "context membership");
    const bool logical = registry.context_kind(shared) == ExecutionKind::externally_managed_process &&
        registry.context_kind(independent) == ExecutionKind::trusted_in_process &&
        !registry.is_os_isolation_verified(shared) && !registry.is_os_isolation_verified(independent);
    require(cross && duplicate && logical, "binding admission or logical attestation");
    require(registry.fail_context(shared, ExecutionFailure::boundary_lost), "report shared context loss");
    const auto failed = std::count_if(members.begin(), members.end(), [&](auto w){ return s.worker_state(w) == WorkerLifecycleState::failed && !s.is_worker_live(w); });
    const auto cleared = std::count_if(members.begin(), members.end(), [&](auto w){ return !registry.context_of(w); });
    const bool sibling = s.is_domain_live(b) && s.worker_state(survivor) == WorkerLifecycleState::running &&
        s.is_worker_live(survivor) && registry.context_state(independent) == ExecutionState::active &&
        registry.context_of(survivor) == independent && registry.bound_workers(independent) == std::vector<WorkerHandle>{survivor};
    require(failed == 2 && cleared == 2 && sibling && registry.context_state(shared) == ExecutionState::failed &&
            registry.bound_workers(shared).empty() && s.domain_state(a) == DomainLifecycleState::running, "context failure propagation");
    std::cout << "workers_bound=" << members.size() << " cross_domain_denied=" << cross
              << " duplicate_denied=" << duplicate << " logical_only=" << logical
              << " failed_workers=" << failed << " bindings_cleared=" << cleared << " sibling_preserved=" << sibling << '\n';
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 1) baseline();
        else if (argc == 2 && std::string_view{argv[1]} == "--delegation") delegation();
        else if (argc == 2 && std::string_view{argv[1]} == "--resources") resources();
        else if (argc == 2 && std::string_view{argv[1]} == "--lifecycle") lifecycle();
        else if (argc == 2 && std::string_view{argv[1]} == "--bindings") bindings();
        else {
            std::cerr << "Usage: hierarchical_execution_system [--delegation | --resources | --lifecycle | --bindings]\n";
            return 2;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Hierarchical execution check failed: " << error.what() << '\n';
        return 1;
    }
}
