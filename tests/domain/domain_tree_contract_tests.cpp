// Workers v0.5.0-preview.2: GREEN Domain Tree contract tests.
// The eight preview.1 RED scenarios now execute real production assertions.
// Two further tests cover invalid handles and generation-based slot reuse.
#include <catch2/catch_test_macros.hpp>

#include <Workers/runtime/domain_tree.hpp>

#include <atomic>
#include <cstddef>
#include <thread>
#include <vector>

// Proposed *internal* implementation seam, not a stabilized public API:
// namespace Workers::runtime {
//   class DomainTree {
//   public:
//     DomainHandle root() const;
//     std::optional<DomainHandle> create_child(DomainHandle parent);
//     std::optional<WorkerHandle> attach_worker(DomainHandle domain);
//     std::optional<DomainHandle> parent(DomainHandle domain) const;
//     bool is_live(DomainHandle domain) const;
//     bool is_worker_live(WorkerHandle worker) const;
//     std::size_t worker_count(DomainHandle domain) const;
//     bool is_ancestor(DomainHandle ancestor, DomainHandle descendant) const;
//     bool stop_subtree(DomainHandle domain);
//   };
// }
// All operations must be synchronized for concurrent access. Handles must
// include supervisor identity and generation (no raw PID or pointer identity).

using Workers::runtime::DomainTree;

TEST_CASE("Domain tree has one live, parentless host root", "[domain][tree]") {
  DomainTree tree;
  const auto root = tree.root();
  REQUIRE(tree.is_live(root));
  REQUIRE_FALSE(tree.parent(root).has_value());
  REQUIRE(tree.root() == root);
}

TEST_CASE("Domain tree owns two siblings under their unique parent", "[domain][tree]") {
  DomainTree tree;
  const auto root = tree.root();
  const auto a = tree.create_child(root);
  const auto b = tree.create_child(root);
  REQUIRE(a.has_value());
  REQUIRE(b.has_value());
  REQUIRE(*a != *b);
  REQUIRE(tree.parent(*a) == root);
  REQUIRE(tree.parent(*b) == root);
  REQUIRE(tree.is_ancestor(root, *a));
  REQUIRE(tree.is_ancestor(root, *b));
  REQUIRE_FALSE(tree.is_ancestor(*a, *b));
  REQUIRE_FALSE(tree.is_ancestor(*b, *a));
}

TEST_CASE("Domain tree supports three nested levels without parent cycles", "[domain][tree]") {
  DomainTree tree;
  const auto root = tree.root();
  const auto a = tree.create_child(root);
  REQUIRE(a.has_value());
  const auto b = tree.create_child(*a);
  REQUIRE(b.has_value());
  const auto c = tree.create_child(*b);
  REQUIRE(c.has_value());
  REQUIRE(tree.parent(*a) == root);
  REQUIRE(tree.parent(*b) == *a);
  REQUIRE(tree.parent(*c) == *b);
  REQUIRE(tree.is_ancestor(root, *c));
  REQUIRE(tree.is_ancestor(*a, *c));
  REQUIRE_FALSE(tree.is_ancestor(*c, root));
  REQUIRE_FALSE(tree.is_ancestor(*c, *a));
  REQUIRE_FALSE(tree.is_ancestor(*a, *a));
}

TEST_CASE("Multiple logical workers share one non-isolated domain", "[domain][worker]") {
  DomainTree tree;
  const auto domain = tree.create_child(tree.root());
  REQUIRE(domain.has_value());
  const auto w1 = tree.attach_worker(*domain);
  const auto w2 = tree.attach_worker(*domain);
  REQUIRE(w1.has_value());
  REQUIRE(w2.has_value());
  REQUIRE(*w1 != *w2);
  REQUIRE(tree.is_worker_live(*w1));
  REQUIRE(tree.is_worker_live(*w2));
  REQUIRE(tree.worker_count(*domain) == 2);
  REQUIRE(tree.worker_count(tree.root()) == 0);
}

TEST_CASE("Stopping a subtree invalidates descendants but preserves siblings", "[domain][lifecycle]") {
  DomainTree tree;
  const auto a = tree.create_child(tree.root());
  const auto sibling = tree.create_child(tree.root());
  REQUIRE(a.has_value());
  REQUIRE(sibling.has_value());
  const auto grandchild = tree.create_child(*a);
  REQUIRE(grandchild.has_value());
  const auto worker = tree.attach_worker(*grandchild);
  REQUIRE(worker.has_value());
  REQUIRE(tree.stop_subtree(*a));
  REQUIRE_FALSE(tree.is_live(*a));
  REQUIRE_FALSE(tree.is_live(*grandchild));
  REQUIRE_FALSE(tree.is_worker_live(*worker));
  REQUIRE(tree.is_live(*sibling));
  REQUIRE(tree.is_live(tree.root()));
}

TEST_CASE("Stale domain handles cannot resurrect or mutate a new domain", "[domain][identity]") {
  DomainTree tree;
  const auto old = tree.create_child(tree.root());
  REQUIRE(old.has_value());
  REQUIRE(tree.stop_subtree(*old));
  const auto newer = tree.create_child(tree.root());
  REQUIRE(newer.has_value());
  REQUIRE(*old != *newer);
  REQUIRE_FALSE(tree.is_live(*old));
  REQUIRE_FALSE(tree.create_child(*old).has_value());
  REQUIRE_FALSE(tree.attach_worker(*old).has_value());
  REQUIRE(tree.is_live(*newer));
}

TEST_CASE("A domain handle from another supervisor is rejected", "[domain][identity]") {
  DomainTree first;
  DomainTree second;
  const auto foreign = first.create_child(first.root());
  REQUIRE(foreign.has_value());
  REQUIRE_FALSE(second.is_live(*foreign));
  REQUIRE_FALSE(second.create_child(*foreign).has_value());
  REQUIRE_FALSE(second.attach_worker(*foreign).has_value());
}

TEST_CASE("Concurrent child creation preserves unique identities and one parent", "[domain][concurrency]") {
  DomainTree tree;
  const auto root = tree.root();
  constexpr std::size_t count = 24;
  std::vector<decltype(tree.create_child(root))> results(count);
  std::vector<std::thread> threads;
  threads.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    threads.emplace_back([&, i] { results[i] = tree.create_child(root); });
  }
  for (auto& thread : threads) thread.join();
  for (std::size_t i = 0; i < count; ++i) {
    REQUIRE(results[i].has_value());
    REQUIRE(tree.parent(*results[i]) == root);
    for (std::size_t j = 0; j < i; ++j) {
      REQUIRE(*results[i] != *results[j]);
    }
  }
}

TEST_CASE("Host root cannot be stopped and invalid domain handles are rejected", "[domain][tree][lifecycle]") {
  DomainTree first;
  DomainTree second;
  const auto root = first.root();
  REQUIRE_FALSE(first.stop_subtree(root));
  REQUIRE(first.is_live(root));
  REQUIRE_FALSE(first.stop_subtree(second.root()));
  REQUIRE_FALSE(first.parent(second.root()).has_value());
  REQUIRE_FALSE(first.is_ancestor(second.root(), root));
  REQUIRE(first.worker_count(second.root()) == 0);
}

TEST_CASE("Reused domain and worker slots do not revive stale handles", "[domain][tree][identity]") {
  DomainTree tree;
  const auto root = tree.root();
  const auto first = tree.create_child(root);
  REQUIRE(first.has_value());
  const auto worker = tree.attach_worker(*first);
  REQUIRE(worker.has_value());
  REQUIRE(tree.worker_count(*first) == 1);
  REQUIRE(tree.stop_subtree(*first));
  REQUIRE_FALSE(tree.is_worker_live(*worker));
  REQUIRE(tree.worker_count(*first) == 0);
  const auto replacement = tree.create_child(root);
  REQUIRE(replacement.has_value());
  REQUIRE(*replacement != *first);
  const auto new_worker = tree.attach_worker(*replacement);
  REQUIRE(new_worker.has_value());
  REQUIRE(*new_worker != *worker);
  REQUIRE(tree.is_worker_live(*new_worker));
  REQUIRE_FALSE(tree.is_worker_live(*worker));
  REQUIRE_FALSE(tree.stop_subtree(*first));
  REQUIRE(tree.is_live(*replacement));
  DomainTree foreign;
  const auto foreign_worker = foreign.attach_worker(foreign.root());
  REQUIRE(foreign_worker.has_value());
  REQUIRE_FALSE(tree.is_worker_live(*foreign_worker));
}

TEST_CASE("Domain equality distinguishes owner slot and generation", "[domain][identity][coverage]") {
  DomainTree first;
  DomainTree second;
  const auto root = first.root();
  REQUIRE(root == first.root());
  REQUIRE_FALSE(root == second.root()); // owner mismatch
  const auto older = first.create_child(root);
  REQUIRE(older.has_value());
  REQUIRE_FALSE(root == *older); // slot mismatch
  REQUIRE(*older == *older);
  REQUIRE(first.stop_subtree(*older));
  const auto newer = first.create_child(root);
  REQUIRE(newer.has_value());
  REQUIRE_FALSE(*older == *newer); // generation mismatch on a reused slot
  REQUIRE(*newer == *newer);
}
