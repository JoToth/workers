// Workers v0.5.0-preview.5 — RES-01/RES-03 resource-accounting RED.
// A deterministic contract for LOGICAL resource reservation and hierarchy
// admission, NOT Linux cgroup/rlimit enforcement (RES-02 comes later).
//
// Provisional next-GREEN API (not stabilized):
//   #include <Workers/runtime/domain_resources.hpp>
//   struct ResourceLimits {
//     size_t max_depth, max_children, max_descendants;
//     uint64_t max_reserved_bytes, max_reserved_processes;
//   };
//   struct ResourceAmounts { uint64_t bytes, processes; };
//   DomainTree(ResourceLimits host_limits);
//   create_child(parent, CapabilitySet grant, ResourceLimits limits);
//   reserve_resources(domain, ResourceAmounts) -> bool;
//   release_resources(domain, ResourceAmounts) -> bool;
//   resource_usage(domain) -> optional<ResourceAmounts>;
//
// Defined semantics: depth(root)=0; max_children counts direct *live* children;
// max_descendants counts all live descendants; a domain limit applies to all
// direct and descendant reservations. A child's resource limits must not exceed
// its parent's corresponding limits. Child limits are hard ceilings, not
// preallocated guaranteed capacity: actual reservations count once against
// every ancestor and cannot exceed ANY ancestor ceiling. Creation checks and
// reservation updates must be atomic; failed operations leave no mutations.
// Releases reject underflow and do not modify accounting on failure. Stopping
// a subtree releases its accounted resources exactly once; stale handles fail.

#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/domain_tree.hpp>

#include <atomic>
#include <initializer_list>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <thread>
#include <vector>

#if __has_include(<Workers/runtime/domain_resources.hpp>)
#include <Workers/runtime/domain_resources.hpp>
#define WORKERS_RESOURCE_CONTRACT_AVAILABLE 1
#else
#define WORKERS_RESOURCE_CONTRACT_AVAILABLE 0
#endif

using Workers::runtime::DomainTree;

#if WORKERS_RESOURCE_CONTRACT_AVAILABLE
namespace {
using Workers::runtime::Capability;
using Workers::runtime::CapabilitySet;
using Workers::runtime::ResourceLimits;
using Workers::runtime::ResourceAmounts;

CapabilitySet can_create() {
  return CapabilitySet::of({Capability::create_domain});
}
ResourceLimits limits(std::size_t depth = 8, std::size_t children = 32,
                      std::size_t descendants = 128,
                      std::uint64_t bytes = 4096, std::uint64_t processes = 16) {
  return {depth, children, descendants, bytes, processes};
}
ResourceAmounts demand(std::uint64_t bytes, std::uint64_t processes = 0) {
  return {bytes, processes};
}
}

TEST_CASE("RES-01 root has a bounded and queryable resource envelope", "[domain][resource]") {
  DomainTree tree(limits(4, 3, 6, 1024, 4));
  const auto root = tree.root();
  const auto usage = tree.resource_usage(root);
  REQUIRE(usage.has_value());
  REQUIRE(usage->bytes == 0);
  REQUIRE(usage->processes == 0);
  REQUIRE(tree.reserve_resources(root, demand(1024, 4)));
  REQUIRE_FALSE(tree.reserve_resources(root, demand(1, 0)));
  REQUIRE_FALSE(tree.reserve_resources(root, demand(0, 1)));
}

TEST_CASE("RES-01 direct child admission obeys the parent child-count limit", "[domain][resource]") {
  DomainTree tree(limits(5, 2, 10));
  const auto root = tree.root();
  REQUIRE(tree.create_child(root, can_create(), limits()).has_value() == false); // child limits cannot exceed root
  const auto first = tree.create_child(root, can_create(), limits(5, 2, 10));
  const auto second = tree.create_child(root, can_create(), limits(5, 2, 10));
  REQUIRE(first.has_value());
  REQUIRE(second.has_value());
  REQUIRE_FALSE(tree.create_child(root, can_create(), limits(5, 2, 10)).has_value());
  REQUIRE(tree.is_live(*first));
  REQUIRE(tree.is_live(*second));
}

TEST_CASE("RES-01 nested descendants are bounded at every ancestor", "[domain][resource]") {
  DomainTree tree(limits(6, 4, 3));
  const auto a = tree.create_child(tree.root(), can_create(), limits(6, 4, 3));
  REQUIRE(a.has_value());
  const auto b = tree.create_child(*a, can_create(), limits(6, 4, 3));
  const auto c = tree.create_child(*b, can_create(), limits(6, 4, 3));
  REQUIRE(b.has_value());
  REQUIRE(c.has_value());
  REQUIRE_FALSE(tree.create_child(*a, can_create(), limits(6, 4, 3)).has_value());
  REQUIRE(tree.is_live(*c));
}

TEST_CASE("RES-01 depth limit counts from the host root", "[domain][resource]") {
  DomainTree tree(limits(2));
  const auto a = tree.create_child(tree.root(), can_create(), limits(2));
  REQUIRE(a.has_value());
  const auto b = tree.create_child(*a, can_create(), limits(2));
  REQUIRE(b.has_value());
  REQUIRE_FALSE(tree.create_child(*b, can_create(), limits(2)).has_value());
}

TEST_CASE("RES-01 explicit child resource limits must narrow", "[domain][resource]") {
  DomainTree tree(limits(5, 5, 10, 500, 3));
  const auto root = tree.root();
  REQUIRE_FALSE(tree.create_child(root, can_create(), limits(5, 5, 10, 501, 3)).has_value());
  REQUIRE_FALSE(tree.create_child(root, can_create(), limits(5, 5, 10, 500, 4)).has_value());
  const auto child = tree.create_child(root, can_create(), limits(5, 2, 4, 200, 1));
  REQUIRE(child.has_value());
  REQUIRE_FALSE(tree.reserve_resources(*child, demand(201, 0)));
  REQUIRE_FALSE(tree.reserve_resources(*child, demand(0, 2)));
  REQUIRE(tree.reserve_resources(*child, demand(200, 1)));
}

TEST_CASE("RES-01 sibling reservations share the root envelope", "[domain][resource]") {
  DomainTree tree(limits(5, 5, 10, 100, 2));
  const auto a = tree.create_child(tree.root(), can_create(), limits(5, 5, 10, 100, 2));
  const auto b = tree.create_child(tree.root(), can_create(), limits(5, 5, 10, 100, 2));
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());
  REQUIRE(tree.reserve_resources(*a, demand(70, 1)));
  REQUIRE_FALSE(tree.reserve_resources(*b, demand(31, 0)));
  REQUIRE_FALSE(tree.reserve_resources(*b, demand(0, 2)));
  REQUIRE(tree.reserve_resources(*b, demand(30, 1)));
  const auto total = tree.resource_usage(tree.root());
  REQUIRE(total.has_value());
  REQUIRE(total->bytes == 100);
  REQUIRE(total->processes == 2);
}

TEST_CASE("RES-01 three-level reservations charge every ancestor exactly once", "[domain][resource]") {
  DomainTree tree(limits(5, 5, 10, 1000, 4));
  const auto a = tree.create_child(tree.root(), can_create(), limits(5, 5, 10, 400, 2));
  REQUIRE(a.has_value());
  const auto b = tree.create_child(*a, can_create(), limits(5, 5, 10, 200, 1));
  REQUIRE(b.has_value());
  REQUIRE(tree.reserve_resources(*b, demand(150, 1)));
  for (const auto domain : {tree.root(), *a, *b}) {
    const auto usage = tree.resource_usage(domain);
    REQUIRE(usage.has_value());
    REQUIRE(usage->bytes == 150);
    REQUIRE(usage->processes == 1);
  }
  REQUIRE_FALSE(tree.reserve_resources(*a, demand(251)));
}

TEST_CASE("RES-03 failed reservation and release are transactional", "[domain][resource]") {
  DomainTree tree(limits(5, 5, 10, 100, 2));
  const auto a = tree.create_child(tree.root(), can_create(), limits(5, 5, 10, 100, 2));
  REQUIRE(a.has_value());
  REQUIRE(tree.reserve_resources(*a, demand(80, 1)));
  REQUIRE_FALSE(tree.reserve_resources(*a, demand(21, 2)));
  REQUIRE_FALSE(tree.release_resources(*a, demand(81, 1)));
  REQUIRE_FALSE(tree.release_resources(*a, demand(0, 2)));
  const auto usage = tree.resource_usage(tree.root());
  REQUIRE(usage.has_value());
  REQUIRE(usage->bytes == 80);
  REQUIRE(usage->processes == 1);
  REQUIRE(tree.release_resources(*a, demand(80, 1)));
  REQUIRE_FALSE(tree.release_resources(*a, demand(80, 1)));
  REQUIRE(tree.resource_usage(tree.root())->bytes == 0);
}

TEST_CASE("RES-01 arithmetic overflow fails closed without ledger corruption", "[domain][resource]") {
  DomainTree tree(limits(4, 4, 8, std::numeric_limits<std::uint64_t>::max(), 2));
  REQUIRE(tree.reserve_resources(tree.root(), demand(std::numeric_limits<std::uint64_t>::max()-3)));
  REQUIRE_FALSE(tree.reserve_resources(tree.root(), demand(4)));
  REQUIRE(tree.resource_usage(tree.root())->bytes == std::numeric_limits<std::uint64_t>::max()-3);
}

TEST_CASE("RES-03 stopping one subtree releases its usage but preserves siblings", "[domain][resource]") {
  DomainTree tree(limits(5, 5, 10, 100, 3));
  const auto a = tree.create_child(tree.root(), can_create(), limits(5, 5, 10, 100, 3));
  const auto b = tree.create_child(tree.root(), can_create(), limits(5, 5, 10, 100, 3));
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());
  const auto grandchild = tree.create_child(*a, can_create(), limits(5, 5, 10, 100, 3));
  REQUIRE(grandchild.has_value());
  REQUIRE(tree.reserve_resources(*grandchild, demand(60, 1)));
  REQUIRE(tree.reserve_resources(*b, demand(20, 1)));
  REQUIRE(tree.stop_subtree(*a));
  REQUIRE_FALSE(tree.stop_subtree(*a));
  REQUIRE_FALSE(tree.resource_usage(*grandchild).has_value());
  REQUIRE_FALSE(tree.release_resources(*grandchild, demand(60, 1)));
  REQUIRE(tree.resource_usage(tree.root())->bytes == 20);
  REQUIRE(tree.resource_usage(tree.root())->processes == 1);
  REQUIRE(tree.reserve_resources(*b, demand(80, 2)));
}

TEST_CASE("RES-03 stale and foreign handles cannot charge or release usage", "[domain][resource]") {
  DomainTree first(limits());
  DomainTree other(limits());
  const auto child = first.create_child(first.root(), can_create(), limits());
  REQUIRE(child.has_value());
  REQUIRE_FALSE(other.reserve_resources(*child, demand(10)));
  REQUIRE_FALSE(other.release_resources(*child, demand(10)));
  REQUIRE(first.stop_subtree(*child));
  const auto replacement = first.create_child(first.root(), can_create(), limits());
  REQUIRE(replacement.has_value());
  REQUIRE_FALSE(first.reserve_resources(*child, demand(10)));
  REQUIRE_FALSE(first.release_resources(*child, demand(10)));
  REQUIRE(first.reserve_resources(*replacement, demand(10)));
  REQUIRE(first.resource_usage(first.root())->bytes == 10);
}

TEST_CASE("RES-01 concurrent reservation races never oversubscribe ancestors", "[domain][resource][concurrency]") {
  DomainTree tree(limits(5, 64, 128, 100, 10));
  constexpr std::size_t n = 20;
  std::vector<Workers::runtime::DomainHandle> children;
  for (std::size_t i=0; i<n; ++i) {
    const auto child=tree.create_child(tree.root(), can_create(), limits(5, 64, 128, 100, 10));
    REQUIRE(child.has_value());
    children.push_back(*child);
  }
  std::atomic<int> admitted{0};
  std::vector<std::thread> threads;
  for (std::size_t i=0; i<n; ++i) {
    threads.emplace_back([&,i] { if (tree.reserve_resources(children[i], demand(10,1))) ++admitted; });
  }
  for (auto& t : threads) t.join();
  REQUIRE(admitted == 10);
  REQUIRE(tree.resource_usage(tree.root())->bytes == 100);
  REQUIRE(tree.resource_usage(tree.root())->processes == 10);
}

#else
#define RED_RESOURCE_CASE(name, reason) \
  TEST_CASE(name, "[domain][resource][RED]") { FAIL(reason); }

RED_RESOURCE_CASE("RES-01 root has a bounded and queryable resource envelope", "RED RES-01: host resource limits and usage ledger are absent")
RED_RESOURCE_CASE("RES-01 direct child admission obeys the parent child-count limit", "RED RES-01: child-count admission is absent")
RED_RESOURCE_CASE("RES-01 nested descendants are bounded at every ancestor", "RED RES-01: ancestor descendant-count admission is absent")
RED_RESOURCE_CASE("RES-01 depth limit counts from the host root", "RED RES-01: configured nesting depth is not enforced")
RED_RESOURCE_CASE("RES-01 explicit child resource limits must narrow", "RED RES-01: resource envelopes cannot be narrowed")
RED_RESOURCE_CASE("RES-01 sibling reservations share the root envelope", "RED RES-01: sibling reservations are not summed at their parent")
RED_RESOURCE_CASE("RES-01 three-level reservations charge every ancestor exactly once", "RED RES-01: ancestor-wide resource accounting is absent")
RED_RESOURCE_CASE("RES-03 failed reservation and release are transactional", "RED RES-03: atomic reservation/rollback and release are absent")
RED_RESOURCE_CASE("RES-01 arithmetic overflow fails closed without ledger corruption", "RED RES-01: reservation arithmetic is not overflow-safe")
RED_RESOURCE_CASE("RES-03 stopping one subtree releases its usage but preserves siblings", "RED RES-03: subtree resource reclamation is absent")
RED_RESOURCE_CASE("RES-03 stale and foreign handles cannot charge or release usage", "RED RES-03: resource accounting is not handle-scoped")
RED_RESOURCE_CASE("RES-01 concurrent reservation races never oversubscribe ancestors", "RED RES-01: concurrent reservation admission is absent")
#undef RED_RESOURCE_CASE
#endif
