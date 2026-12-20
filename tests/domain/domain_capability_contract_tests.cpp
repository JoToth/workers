// Workers v0.5.0-preview.3: POL-01 capability-delegation RED contract.
// The production capability interface is intentionally absent in this RED.
// When the interface is introduced, the SAME cases compile their real
// assertions rather than merely passing because a header exists.
//
// Proposed internal seam (NOT a frozen public/security API):
//   <Workers/runtime/domain_capabilities.hpp>
//   enum class Capability { create_domain, filesystem_read, filesystem_write,
//                           network_egress, host_api };
//   CapabilitySet::of({Capability::...});
//   CapabilitySet::contains(Capability); operator==;
//   DomainTree::create_child(parent, explicitly_granted_capabilities);
//   DomainTree::effective_capabilities(domain) -> optional<CapabilitySet>;
//
// The existing create_child(parent) overload must remain safe: it may inherit
// the parent's own effective rights, but must never create a child with more
// authority or bypass the create_domain admission check. These are LOGICAL
// capabilities: no file, network, or OS isolation is claimed by these tests.

#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/domain_tree.hpp>

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <thread>
#include <vector>

#if __has_include(<Workers/runtime/domain_capabilities.hpp>)
#include <Workers/runtime/domain_capabilities.hpp>
#define WORKERS_CAPABILITY_CONTRACT_AVAILABLE 1
#else
#define WORKERS_CAPABILITY_CONTRACT_AVAILABLE 0
#endif

using Workers::runtime::DomainTree;

#if WORKERS_CAPABILITY_CONTRACT_AVAILABLE
namespace {
using Workers::runtime::Capability;
using Workers::runtime::CapabilitySet;
using C = Capability;

CapabilitySet rights(std::initializer_list<Capability> items) {
  return CapabilitySet::of(items);
}

void expect_rights(const DomainTree& tree, Workers::runtime::DomainHandle domain,
                   const CapabilitySet& expected) {
  const auto actual = tree.effective_capabilities(domain);
  REQUIRE(actual.has_value());
  REQUIRE(*actual == expected);
}
} // namespace

TEST_CASE("POL-01 host root begins with explicitly identifiable logical authority", "[domain][capability]") {
  DomainTree tree;
  const auto root = tree.root();
  const auto effective = tree.effective_capabilities(root);
  REQUIRE(effective.has_value());
  REQUIRE(effective->contains(C::create_domain));
  REQUIRE(effective->contains(C::filesystem_read));
  REQUIRE(effective->contains(C::filesystem_write));
  REQUIRE(effective->contains(C::network_egress));
  REQUIRE(effective->contains(C::host_api));
}

TEST_CASE("POL-01 explicit child grant is exact rather than ambient inheritance", "[domain][capability]") {
  DomainTree tree;
  const auto grant = rights({C::filesystem_read});
  const auto child = tree.create_child(tree.root(), grant);
  REQUIRE(child.has_value());
  expect_rights(tree, *child, grant);
  const auto effective = tree.effective_capabilities(*child);
  REQUIRE_FALSE(effective->contains(C::network_egress));
  REQUIRE_FALSE(effective->contains(C::filesystem_write));
  REQUIRE_FALSE(effective->contains(C::host_api));
  REQUIRE_FALSE(effective->contains(C::create_domain));
}

TEST_CASE("POL-01 escalation is rejected without a partially created child", "[domain][capability]") {
  DomainTree tree;
  const auto limited = tree.create_child(tree.root(), rights({C::create_domain, C::filesystem_read}));
  REQUIRE(limited.has_value());
  REQUIRE_FALSE(tree.create_child(*limited, rights({C::filesystem_write})).has_value());
  REQUIRE_FALSE(tree.create_child(*limited, rights({C::filesystem_read, C::network_egress})).has_value());
  expect_rights(tree, *limited, rights({C::create_domain, C::filesystem_read}));
  const auto allowed = tree.create_child(*limited, rights({C::filesystem_read}));
  REQUIRE(allowed.has_value());
  REQUIRE(tree.parent(*allowed) == *limited);
  expect_rights(tree, *allowed, rights({C::filesystem_read}));
}

TEST_CASE("POL-01 siblings receive independent explicit grants", "[domain][capability]") {
  DomainTree tree;
  const auto reader = tree.create_child(tree.root(), rights({C::filesystem_read}));
  const auto net = tree.create_child(tree.root(), rights({C::network_egress}));
  REQUIRE(reader.has_value());
  REQUIRE(net.has_value());
  REQUIRE(*reader != *net);
  expect_rights(tree, *reader, rights({C::filesystem_read}));
  expect_rights(tree, *net, rights({C::network_egress}));
}

TEST_CASE("POL-01 nested grants can only narrow at every ancestor", "[domain][capability]") {
  DomainTree tree;
  const auto a = tree.create_child(tree.root(), rights({C::create_domain, C::filesystem_read, C::network_egress}));
  REQUIRE(a.has_value());
  const auto b = tree.create_child(*a, rights({C::create_domain, C::filesystem_read}));
  REQUIRE(b.has_value());
  const auto c = tree.create_child(*b, rights({C::filesystem_read}));
  REQUIRE(c.has_value());
  expect_rights(tree, *c, rights({C::filesystem_read}));
  REQUIRE_FALSE(tree.create_child(*b, rights({C::network_egress})).has_value());
  REQUIRE_FALSE(tree.create_child(*b, rights({C::host_api})).has_value());
}

TEST_CASE("POL-01 a nondelegated capability cannot be regifted by a descendant", "[domain][capability]") {
  DomainTree tree;
  const auto a = tree.create_child(tree.root(), rights({C::create_domain, C::filesystem_read}));
  REQUIRE(a.has_value());
  const auto b = tree.create_child(*a, rights({C::create_domain}));
  REQUIRE(b.has_value());
  REQUIRE_FALSE(tree.create_child(*b, rights({C::filesystem_read})).has_value());
  expect_rights(tree, *b, rights({C::create_domain}));
}

TEST_CASE("POL-01 domain creation authority is required for explicit and legacy creation", "[domain][capability]") {
  DomainTree tree;
  const auto restricted = tree.create_child(tree.root(), rights({C::filesystem_read}));
  REQUIRE(restricted.has_value());
  REQUIRE_FALSE(tree.create_child(*restricted, rights({})).has_value());
  REQUIRE_FALSE(tree.create_child(*restricted).has_value());
  const auto allowed = tree.create_child(tree.root());
  REQUIRE(allowed.has_value());
  const auto effective = tree.effective_capabilities(*allowed);
  const auto root_rights = tree.effective_capabilities(tree.root());
  REQUIRE(effective.has_value());
  REQUIRE(root_rights.has_value());
  // Legacy create_child(parent) must not escalate beyond the parent.
  REQUIRE(*effective == *root_rights);
}

TEST_CASE("POL-01 an empty grant has zero ambient authority", "[domain][capability]") {
  DomainTree tree;
  const auto inert = tree.create_child(tree.root(), rights({}));
  REQUIRE(inert.has_value());
  expect_rights(tree, *inert, rights({}));
  REQUIRE_FALSE(tree.create_child(*inert).has_value());
}

TEST_CASE("POL-01 stopped and foreign handles have no effective rights or delegation path", "[domain][capability]") {
  DomainTree first;
  DomainTree other;
  const auto child = first.create_child(first.root(), rights({C::create_domain, C::host_api}));
  REQUIRE(child.has_value());
  REQUIRE_FALSE(other.effective_capabilities(*child).has_value());
  REQUIRE_FALSE(other.create_child(*child, rights({})).has_value());
  REQUIRE(first.stop_subtree(*child));
  REQUIRE_FALSE(first.effective_capabilities(*child).has_value());
  REQUIRE_FALSE(first.create_child(*child, rights({})).has_value());
  const auto replacement = first.create_child(first.root(), rights({C::filesystem_read}));
  REQUIRE(replacement.has_value());
  REQUIRE(*replacement != *child);
  expect_rights(first, *replacement, rights({C::filesystem_read}));
}

TEST_CASE("POL-01 subtree stop does not change surviving sibling grants", "[domain][capability]") {
  DomainTree tree;
  const auto a = tree.create_child(tree.root(), rights({C::create_domain, C::filesystem_read}));
  const auto b = tree.create_child(tree.root(), rights({C::network_egress}));
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());
  const auto grandchild = tree.create_child(*a, rights({C::filesystem_read}));
  REQUIRE(grandchild.has_value());
  REQUIRE(tree.stop_subtree(*a));
  REQUIRE_FALSE(tree.effective_capabilities(*a).has_value());
  REQUIRE_FALSE(tree.effective_capabilities(*grandchild).has_value());
  expect_rights(tree, *b, rights({C::network_egress}));
}

TEST_CASE("POL-01 concurrent grants reject escalation without cross-tenant contamination", "[domain][capability][concurrency]") {
  DomainTree tree;
  const auto parent = tree.create_child(tree.root(), rights({C::create_domain, C::filesystem_read}));
  REQUIRE(parent.has_value());
  constexpr std::size_t n = 24;
  std::vector<std::optional<Workers::runtime::DomainHandle>> results(n);
  std::vector<std::thread> threads;
  threads.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    threads.emplace_back([&, i] {
      results[i] = tree.create_child(*parent,
          i % 2 == 0 ? rights({C::filesystem_read}) : rights({C::network_egress}));
    });
  }
  for (auto& thread : threads) thread.join();
  for (std::size_t i = 0; i < n; ++i) {
    if (i % 2 == 0) {
      REQUIRE(results[i].has_value());
      REQUIRE(tree.parent(*results[i]) == *parent);
      expect_rights(tree, *results[i], rights({C::filesystem_read}));
      for (std::size_t j = 0; j < i; j += 2) REQUIRE(*results[i] != *results[j]);
    } else {
      REQUIRE_FALSE(results[i].has_value());
    }
  }
  expect_rights(tree, *parent, rights({C::create_domain, C::filesystem_read}));
}

TEST_CASE("POL-01 workers sharing a domain observe one domain-level authority", "[domain][capability][worker]") {
  DomainTree tree;
  const auto domain = tree.create_child(tree.root(), rights({C::filesystem_read}));
  REQUIRE(domain.has_value());
  const auto first = tree.attach_worker(*domain);
  const auto second = tree.attach_worker(*domain);
  REQUIRE(first.has_value());
  REQUIRE(second.has_value());
  REQUIRE(tree.is_worker_live(*first));
  REQUIRE(tree.is_worker_live(*second));
  expect_rights(tree, *domain, rights({C::filesystem_read}));
}

#else
// Missing-API RED: compilation succeeds in preview.2 and all 12 cases fail
// for the *expected* missing capability-delegation feature, leaving the 9
// existing CTest groups intact. This fallback MUST disappear once the header
// exists; then all 12 cases above exercise production behavior.
#define RED_CAPABILITY_CASE(name, message) \
  TEST_CASE(name, "[domain][capability][RED]") { FAIL(message); }

RED_CAPABILITY_CASE("POL-01 host root begins with explicitly identifiable logical authority",
                    "RED POL-01: Domain capability representation and root authority are absent")
RED_CAPABILITY_CASE("POL-01 explicit child grant is exact rather than ambient inheritance",
                    "RED POL-01: explicit child grants and effective rights are absent")
RED_CAPABILITY_CASE("POL-01 escalation is rejected without a partially created child",
                    "RED POL-01: unauthorized capability escalation is not rejected")
RED_CAPABILITY_CASE("POL-01 siblings receive independent explicit grants",
                    "RED POL-01: sibling domains have no individual effective grants")
RED_CAPABILITY_CASE("POL-01 nested grants can only narrow at every ancestor",
                    "RED POL-01: ancestor-bounded nested delegation is missing")
RED_CAPABILITY_CASE("POL-01 a nondelegated capability cannot be regifted by a descendant",
                    "RED POL-01: missing ancestor authority cannot be prevented from regrant")
RED_CAPABILITY_CASE("POL-01 domain creation authority is required for explicit and legacy creation",
                    "RED POL-01: child creation lacks a capability authorization check")
RED_CAPABILITY_CASE("POL-01 an empty grant has zero ambient authority",
                    "RED POL-01: explicit empty grant cannot be represented")
RED_CAPABILITY_CASE("POL-01 stopped and foreign handles have no effective rights or delegation path",
                    "RED POL-01: effective rights lack handle-generation and supervisor scoping")
RED_CAPABILITY_CASE("POL-01 subtree stop does not change surviving sibling grants",
                    "RED POL-01: subtree capability invalidation is missing")
RED_CAPABILITY_CASE("POL-01 concurrent grants reject escalation without cross-tenant contamination",
                    "RED POL-01: capability admission is not synchronized with domain admission")
RED_CAPABILITY_CASE("POL-01 workers sharing a domain observe one domain-level authority",
                    "RED POL-01: no domain-level effective authority is available to shared workers")
#undef RED_CAPABILITY_CASE
#endif
