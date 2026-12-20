// ProcessPool TDD Slice 01 — runtime RED, not a missing-header compile failure.
#include <Workers/process/process_pool.hpp>
#include <Workers/runtime/process_pool_supervisor.hpp>
#include <Workers/runtime/process_pool_admission.hpp>
#include <Workers/runtime/process_pool_domain_lifecycle.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vector>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <atomic>
#include <thread>
#include "process_pool_slice03_observer.hpp"

using namespace Workers::process;

TEST_CASE("ProcessPool rejects zero configured worker slots", "[process][pool][contract]") {
    const std::vector<ProcessSpec> no_workers;
    ProcessPool pool(no_workers);
    REQUIRE(pool.start().code == ErrorCode::invalid_configuration);
}

// Slice 02 contract: missing executable returns spawn_failed.
TEST_CASE("ProcessPool reports spawn failure for a nonexistent executable", "[process][pool][contract]") {
    ProcessSpec missing; missing.legacy_request_reply = true;
    missing.executable = "/__workers_tdd_missing_binary__/not-a-worker";
    ProcessPool pool(std::vector<ProcessSpec>{missing});
    REQUIRE(pool.start().code == ErrorCode::spawn_failed);
}

// Slice 03 contract: successful start must produce a live OS child.
// A stub returning Status{} cannot satisfy this assertion.
TEST_CASE("ProcessPool starts a real observable child process", "[process][pool][contract]") {
    auto spec = ProcessSpec{}; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child.has_value());
    REQUIRE(::kill(*child, 0) == 0);
}

// Slice 04 RED: starting two configured slots must create two distinct live
// OS children, not one child with two aliases or a success-only status.
// ChildCleanup is constructed before the pool, so it only reaps leaked fixture
// children after the pool's normal lifetime ends.
TEST_CASE("ProcessPool starts two independently observable child processes",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec, spec});
    REQUIRE(pool.start().code == ErrorCode::none);

    std::set<pid_t> live_children;
    for (pid_t pid : slice03::child_pids()) {
        if (!cleanup.before.contains(pid) &&
            slice03::is_executable(pid, spec.executable) &&
            ::kill(pid, 0) == 0) {
            live_children.insert(pid);
        }
    }
    REQUIRE(live_children.size() == 2);
}

// Slice 05 RED: explicit pool shutdown must terminate AND reap every owned
// direct child before returning. A success-only shutdown stub must fail here.
// waitpid(WNOHANG) avoids waiting on a hanging child; ECHILD proves the child
// has been reaped (a zombie is not enough). The pre-pool ChildCleanup is a
// safety net on failing assertions; pool RAII remains the normal fallback.
TEST_CASE("ProcessPool shutdown reaps all owned child processes",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec, spec});
    REQUIRE(pool.start().code == ErrorCode::none);

    std::set<pid_t> owned_children;
    for (pid_t pid : slice03::child_pids()) {
        if (!cleanup.before.contains(pid) &&
            slice03::is_executable(pid, spec.executable) &&
            ::kill(pid, 0) == 0) {
            owned_children.insert(pid);
        }
    }
    REQUIRE(owned_children.size() == 2);
    REQUIRE(pool.shutdown().code == ErrorCode::none);

    for (pid_t pid : owned_children) {
        int status = 0;
        errno = 0;
        const pid_t waited = ::waitpid(pid, &status, WNOHANG);
        // Missing shutdown implementation leaves a live child (waited == 0).
        // Correct shutdown must have reaped it (waited == -1, errno == ECHILD).
        REQUIRE(waited == -1);
        REQUIRE(errno == ECHILD);
    }
    REQUIRE(pool.shutdown().code == ErrorCode::none); // idempotent
}

// Slice 05 RED refinement: a single uncooperative child must not prevent
// shutdown/reaping of other owned slots, and the pool may not return success
// after ProcessWorker had to escalate to SIGKILL on graceful timeout.
TEST_CASE("ProcessPool shutdown reports timeout and still reaps every slot",
          "[process][pool][contract]") {
    ProcessSpec uncooperative; uncooperative.legacy_request_reply = true;
    uncooperative.executable = ECHO_CHILD_PATH;
    uncooperative.arguments = {"ignore-shutdown"};
    uncooperative.startup_timeout = std::chrono::milliseconds{1000};
    uncooperative.shutdown_timeout = std::chrono::milliseconds{40};

    ProcessSpec cooperative = uncooperative;
    cooperative.arguments = {"echo"};
    cooperative.shutdown_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(uncooperative.executable);
    ProcessPool pool(std::vector<ProcessSpec>{uncooperative, cooperative});
    REQUIRE(pool.start().code == ErrorCode::none);

    std::set<pid_t> owned_children;
    for (pid_t pid : slice03::child_pids()) {
        if (!cleanup.before.contains(pid) &&
            slice03::is_executable(pid, uncooperative.executable) &&
            ::kill(pid, 0) == 0) {
            owned_children.insert(pid);
        }
    }
    REQUIRE(owned_children.size() == 2);
    REQUIRE(pool.shutdown().code == ErrorCode::shutdown_timeout);

    for (pid_t pid : owned_children) {
        int status = 0;
        errno = 0;
        REQUIRE(::waitpid(pid, &status, WNOHANG) == -1);
        REQUIRE(errno == ECHILD);
    }
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Slice 06 RED: a failed third slot must synchronously roll back both
// successfully spawned earlier slots. In particular, returning spawn_failed
// while retaining a running OR zombie direct child is not sufficient.
// This case observes every newly created direct child, not only live /proc
// executable symlinks, so a zombie cannot silently satisfy the contract.
TEST_CASE("ProcessPool rolls back all children after partial startup failure",
          "[process][pool][contract]") {
    ProcessSpec healthy; healthy.legacy_request_reply = true;
    healthy.executable = ECHO_CHILD_PATH;
    healthy.arguments = {"echo"};
    healthy.startup_timeout = std::chrono::milliseconds{1000};
    healthy.shutdown_timeout = std::chrono::milliseconds{1000};

    ProcessSpec missing = healthy;
    missing.executable = "/__workers_tdd_missing_binary__/rollback-child";

    // Construct cleanup before the pool: it remains an emergency fallback
    // if the assertion fails, while the pool still owns the two live workers.
    slice03::ChildCleanup cleanup(healthy.executable);
    ProcessPool pool(std::vector<ProcessSpec>{healthy, healthy, missing});
    REQUIRE(pool.start().code == ErrorCode::spawn_failed);

    std::set<pid_t> leftover_children;
    for (pid_t pid : slice03::child_pids()) {
        if (!cleanup.before.contains(pid)) leftover_children.insert(pid);
    }
    REQUIRE(leftover_children.empty());

    // Once start() has failed atomically, shutdown must have nothing to reap.
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Slice 07 RED: reusing a slot after a full shutdown/restart must NOT make an
// old handle valid again. A plain index (or a fixed-generation index) suffers
// an ABA error: it identifies the replacement child as the previous child.
// This case observes the same ProcessPool object's real child lifecycle;
// it does not pretend that a successful start status proves a new lifetime.
TEST_CASE("ProcessPool invalidates stale slot handles across replacement",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(!pool.slot_handle(0).has_value());
    REQUIRE(pool.start().code == ErrorCode::none);

    const auto previous = pool.slot_handle(0);
    REQUIRE(previous.has_value());
    REQUIRE(previous->slot_index == 0);
    REQUIRE(pool.is_current(*previous));
    REQUIRE(!pool.slot_handle(1).has_value());

    REQUIRE(pool.shutdown().code == ErrorCode::none);
    REQUIRE(!pool.is_current(*previous));
    REQUIRE(pool.start().code == ErrorCode::none);

    const auto replacement = pool.slot_handle(0);
    REQUIRE(replacement.has_value());
    REQUIRE(pool.is_current(*replacement));

    // Regression: after a replacement child starts, the earlier generation
    // must remain stale even though its slot index is reused.
    REQUIRE(!pool.is_current(*previous));
    REQUIRE(replacement->generation != previous->generation);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Slice 08: externally SIGKILLed child must produce a real OS exit record,
// distinct from deliberate shutdown. Bounded polling observes wait/reap;
// a status-only or permanently empty stub cannot satisfy the contract.
TEST_CASE("ProcessPool observes unexpected externally signaled child exit",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);

    const auto handle = pool.slot_handle(0);
    REQUIRE(handle.has_value());
    REQUIRE(pool.is_current(*handle));
    REQUIRE(!pool.unexpected_exit(*handle).has_value());

    const auto child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child.has_value());
    REQUIRE(::kill(*child, SIGKILL) == 0);

    std::optional<ProcessExit> observed;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{1200};
    while (std::chrono::steady_clock::now() < deadline) {
        observed = pool.unexpected_exit(*handle);
        if (observed) break;
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    REQUIRE(observed.has_value());
    REQUIRE(observed->kind == ExitKind::signaled);
    REQUIRE(observed->signal == SIGKILL);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
    REQUIRE(!pool.unexpected_exit(*handle).has_value());
}

// Intentional shutdown is not an unexpected child exit, and a stale handle
// must not retrieve an event after the pool has released the slot.
TEST_CASE("ProcessPool does not report intentional shutdown as unexpected exit",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto handle = pool.slot_handle(0);
    REQUIRE(handle.has_value());
    REQUIRE(!pool.unexpected_exit(*handle).has_value());
    REQUIRE(pool.shutdown().code == ErrorCode::none);
    REQUIRE(!pool.unexpected_exit(*handle).has_value());
}


// Slice 09 RED: a supervision tick must replace a child which really died
// unexpectedly. The tick may report success only with an observable real
// replacement child, not merely a Status{} or a cached exit event.
// This slice tests a single eligible crash/restart; budget/backoff and the
// periodic scheduling of ticks are the separately planned Slices 10–14.
TEST_CASE("ProcessPool supervision tick restarts an unexpectedly killed slot",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);

    const auto old_handle = pool.slot_handle(0);
    REQUIRE(old_handle.has_value());
    const auto first_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(first_child.has_value());
    REQUIRE(::kill(*first_child, SIGKILL) == 0);

    std::optional<ProcessExit> death;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{1200};
    while (std::chrono::steady_clock::now() < deadline) {
        death = pool.unexpected_exit(*old_handle);
        if (death) break;
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    REQUIRE(death.has_value());
    REQUIRE(death->kind == ExitKind::signaled);
    REQUIRE(death->signal == SIGKILL);

    REQUIRE(pool.supervise_once().code == ErrorCode::none);

    // Failure should occur *here* on the success-only RED scaffold: it has
    // not launched a new child, even though supervise_once() returned success.
    std::optional<pid_t> replacement;
    for (pid_t pid : slice03::child_pids()) {
        if (!cleanup.before.contains(pid) && pid != *first_child &&
            slice03::is_executable(pid, spec.executable) && ::kill(pid, 0) == 0) {
            replacement = pid;
            break;
        }
    }
    REQUIRE(replacement.has_value());
    REQUIRE(*replacement != *first_child);
    REQUIRE(::kill(*replacement, 0) == 0);
    // A restarted child must not inherit the previous child's authority.
    const auto replacement_handle = pool.slot_handle(0);
    REQUIRE(replacement_handle.has_value());
    REQUIRE(pool.is_current(*replacement_handle));
    REQUIRE(!pool.is_current(*old_handle));
    REQUIRE(replacement_handle->generation != old_handle->generation);
    REQUIRE(!pool.unexpected_exit(*old_handle).has_value());
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// A healthy slot is not eligible for restart: one tick must not create
// duplicate children or replace an otherwise functioning process.
TEST_CASE("ProcessPool supervision tick preserves a healthy child",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto first_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(first_child.has_value());
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    std::set<pid_t> new_children;
    for (pid_t pid : slice03::child_pids()) {
        if (!cleanup.before.contains(pid) &&
            slice03::is_executable(pid, spec.executable) && ::kill(pid, 0) == 0) {
            new_children.insert(pid);
        }
    }
    REQUIRE(new_children == std::set<pid_t>{*first_child});
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Slice 09 restart-failure contract: a missing executable at restart time
// must not be hidden behind success. Using a real executable symlink makes
// startup succeed before the target path is removed; no fault hooks are used.
TEST_CASE("ProcessPool supervision tick reports a failed replacement spawn",
          "[process][pool][contract]") {
    const auto link_path = std::filesystem::temp_directory_path() /
        ("workers-slice09-restart-" + std::to_string(::getpid()));
    struct RemoveLink {
        std::filesystem::path path;
        ~RemoveLink() { std::error_code ec; std::filesystem::remove(path, ec); }
    } remove_link{link_path};
    std::error_code ec;
    std::filesystem::remove(link_path, ec);
    ec.clear();
    std::filesystem::create_symlink(ECHO_CHILD_PATH, link_path, ec);
    REQUIRE(!ec);

    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = link_path;
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};

    slice03::ChildCleanup cleanup(ECHO_CHILD_PATH);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto handle = pool.slot_handle(0);
    REQUIRE(handle.has_value());
    const auto child = slice03::find_live_child(cleanup.before, ECHO_CHILD_PATH);
    REQUIRE(child.has_value());
    REQUIRE(::kill(*child, SIGKILL) == 0);

    std::optional<ProcessExit> observed;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{1200};
    while (std::chrono::steady_clock::now() < deadline) {
        observed = pool.unexpected_exit(*handle);
        if (observed) break;
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    REQUIRE(observed.has_value());
    REQUIRE(observed->kind == ExitKind::signaled);
    std::filesystem::remove(link_path, ec);
    REQUIRE(!ec);

    // This must fail on the original Slice 09 success-only scaffold.
    REQUIRE(pool.supervise_once().code == ErrorCode::spawn_failed);
    REQUIRE(pool.is_current(*handle)); // No successful replacement occurred.
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// A crash in one slot must not invalidate an unrelated healthy slot handle.
// Distinct extra argv markers identify the two real OS children unambiguously.
TEST_CASE("ProcessPool supervision replaces only the crashed slot lifetime",
          "[process][pool][contract]") {
    ProcessSpec victim; victim.legacy_request_reply = true;
    victim.executable = ECHO_CHILD_PATH;
    victim.arguments = {"echo", "slice09-victim"};
    victim.startup_timeout = std::chrono::milliseconds{1000};
    victim.shutdown_timeout = std::chrono::milliseconds{1000};
    ProcessSpec healthy = victim;
    healthy.arguments = {"echo", "slice09-healthy"};

    slice03::ChildCleanup cleanup(victim.executable);
    ProcessPool pool(std::vector<ProcessSpec>{victim, healthy});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto old_victim = pool.slot_handle(0);
    const auto healthy_handle = pool.slot_handle(1);
    REQUIRE(old_victim.has_value());
    REQUIRE(healthy_handle.has_value());

    const auto with_marker = [&](const std::string& marker) -> std::optional<pid_t> {
        for (const pid_t child : slice03::child_pids()) {
            if (cleanup.before.contains(child) ||
                !slice03::is_executable(child, victim.executable)) continue;
            std::ifstream command("/proc/" + std::to_string(child) + "/cmdline", std::ios::binary);
            const std::string argv((std::istreambuf_iterator<char>(command)),
                                   std::istreambuf_iterator<char>{});
            if (argv.find(marker) != std::string::npos) return child;
        }
        return std::nullopt;
    };
    const auto original_victim = with_marker("slice09-victim");
    const auto original_healthy = with_marker("slice09-healthy");
    REQUIRE(original_victim.has_value());
    REQUIRE(original_healthy.has_value());
    REQUIRE(::kill(*original_victim, SIGKILL) == 0);

    std::optional<ProcessExit> observed;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{1200};
    while (std::chrono::steady_clock::now() < deadline) {
        observed = pool.unexpected_exit(*old_victim);
        if (observed) break;
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    REQUIRE(observed.has_value());
    REQUIRE(pool.supervise_once().code == ErrorCode::none);

    const auto new_victim = with_marker("slice09-victim");
    REQUIRE(new_victim.has_value());
    REQUIRE(*new_victim != *original_victim);
    REQUIRE(with_marker("slice09-healthy") == original_healthy);
    REQUIRE(pool.is_current(*healthy_handle));
    REQUIRE(!pool.is_current(*old_victim));
    const auto new_handle = pool.slot_handle(0);
    REQUIRE(new_handle.has_value());
    REQUIRE(pool.is_current(*new_handle));
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}


// Slice 10 RED: a configured finite restart budget must be enforced during
// a *real* repeated-crash workload, rather than only reflected in an API value.
// This helper waits until the actual OS child is reaped and its signal is
// observed before the next supervision tick; failures are behavioral checks.
namespace {
void slice10_kill_and_observe(ProcessPool& pool,
                              ProcessPool::SlotHandle handle, pid_t pid) {
    REQUIRE(::kill(pid, SIGKILL) == 0);
    std::optional<ProcessExit> death;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{1500};
    while (std::chrono::steady_clock::now() < deadline) {
        death = pool.unexpected_exit(handle);
        if (death) break;
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    REQUIRE(death.has_value());
    REQUIRE(death->kind == ExitKind::signaled);
    REQUIRE(death->signal == SIGKILL);
}
} // namespace

// One allowed restart followed by a second crash inside the SAME time window
// must be rejected with resource_limit. The second restart must not spawn a
// replacement, even if supervise_once() would otherwise report success.
TEST_CASE("ProcessPool rolling restart budget refuses a second crash restart",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice10-budget"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec},
                     RestartBudget{1, std::chrono::minutes{5}});
    REQUIRE(pool.start().code == ErrorCode::none);

    const auto original = pool.slot_handle(0);
    REQUIRE(original.has_value());
    const auto child1 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child1.has_value());
    slice10_kill_and_observe(pool, *original, *child1);
    REQUIRE(pool.supervise_once().code == ErrorCode::none);

    const auto after_first_restart = pool.slot_handle(0);
    REQUIRE(after_first_restart.has_value());
    REQUIRE(!pool.is_current(*original));
    const auto child2 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child2.has_value());
    REQUIRE(*child2 != *child1);
    slice10_kill_and_observe(pool, *after_first_restart, *child2);

    // Intended RED: the policy-accepting scaffold still restarts the child,
    // returning ErrorCode::none (0) instead of resource_limit (7).
    REQUIRE(pool.supervise_once().code == ErrorCode::resource_limit);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// A rolling time window is not a permanent lifetime counter: after the
// configured window expires, another crash is eligible for a real restart.
// This is an independent positive behavior requirement for Slice 10 GREEN.
TEST_CASE("ProcessPool rolling restart budget recovers after its window expires",
          "[process][pool][contract]") {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice10-window"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    spec.shutdown_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec},
                     RestartBudget{1, std::chrono::milliseconds{200}});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto original = pool.slot_handle(0);
    REQUIRE(original.has_value());
    const auto child1 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child1.has_value());
    slice10_kill_and_observe(pool, *original, *child1);
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    const auto after_first_restart = pool.slot_handle(0);
    REQUIRE(after_first_restart.has_value());
    const auto child2 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child2.has_value());
    REQUIRE(*child2 != *child1);

    std::this_thread::sleep_for(std::chrono::milliseconds{450});
    slice10_kill_and_observe(pool, *after_first_restart, *child2);
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    const auto child3 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child3.has_value());
    REQUIRE(*child3 != *child2);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}


// Slice 11 RED — bounded exponential restart backoff. The policy-accepting
// scaffold has no scheduling behavior; it will immediately restart the first
// killed child. This is intentionally a *runtime* assertion on an actual OS
// child, not a configuration-only or compile-failure test.
//
// A supervision tick is nonblocking: a deferred restart returns success without
// creating a replacement. Subsequent caller-driven ticks can start it after
// 400ms, after 800ms for the next crash, and after the 1000ms cap for the
// third crash (rather than the uncapped 1600ms).
TEST_CASE("ProcessPool applies capped exponential backoff to repeated crash restarts",
          "[process][pool][contract]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice11-backoff"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec},
                     RestartBackoff{400ms, 1000ms});
    REQUIRE(pool.start().code == ErrorCode::none);

    const auto first_handle = pool.slot_handle(0);
    REQUIRE(first_handle.has_value());
    const auto child1 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child1.has_value());
    slice10_kill_and_observe(pool, *first_handle, *child1);

    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    // Intended RED: the old supervision tick respawns immediately, disregarding
    // the configured initial delay. It may not create a replacement yet.
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    REQUIRE(pool.is_current(*first_handle));

    std::this_thread::sleep_for(540ms);
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    const auto child2 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child2.has_value());
    REQUIRE(*child2 != *child1);
    const auto second_handle = pool.slot_handle(0);
    REQUIRE(second_handle.has_value());
    REQUIRE(!pool.is_current(*first_handle));
    slice10_kill_and_observe(pool, *second_handle, *child2);

    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    std::this_thread::sleep_for(500ms); // less than 800ms; must still defer
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    std::this_thread::sleep_for(430ms); // beyond 800ms
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    const auto child3 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child3.has_value());
    REQUIRE(*child3 != *child2);
    const auto third_handle = pool.slot_handle(0);
    REQUIRE(third_handle.has_value());
    slice10_kill_and_observe(pool, *third_handle, *child3);

    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    std::this_thread::sleep_for(1120ms); // capped at 1000ms, not 1600ms
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    const auto child4 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child4.has_value());
    REQUIRE(*child4 != *child3);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}


// Slice 12 RED: restart-storm protection differs fundamentally from the
// rolling RestartBudget of Slice 10. Two *crashes* of the same slot within
// the guard window must trip a latched fail-closed state, even though the
// first child was successfully restarted. After the window passes, repeated
// supervise_once() calls must NOT revive the crashed child in this lifetime.
// No direct child spawn or exit is simulated: SIGKILL and PPid/PID observation
// are real OS operations. The RED scaffold accepts but ignores this policy.
TEST_CASE("ProcessPool latches fail closed after a two-crash restart storm",
          "[process][pool][contract]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice12-storm"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec}, RestartStormGuard{2, 2000ms});
    REQUIRE(pool.start().code == ErrorCode::none);

    const auto original = pool.slot_handle(0);
    REQUIRE(original.has_value());
    const auto first_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(first_child.has_value());
    slice10_kill_and_observe(pool, *original, *first_child);
    REQUIRE(pool.supervise_once().code == ErrorCode::none);

    const auto restarted = pool.slot_handle(0);
    REQUIRE(restarted.has_value());
    REQUIRE(!pool.is_current(*original));
    const auto second_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(second_child.has_value());
    REQUIRE(*second_child != *first_child);
    slice10_kill_and_observe(pool, *restarted, *second_child);

    // Intended runtime RED: current supervision eagerly replaces the killed
    // child and returns none, instead of tripping the configured storm guard.
    REQUIRE(pool.supervise_once().code == ErrorCode::resource_limit);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    const auto after_trip = pool.slot_handle(0);
    REQUIRE(after_trip.has_value());
    REQUIRE(after_trip->generation == restarted->generation);

    // Fail-closed is latched: a rolling-window reset must not automatically
    // clear the circuit breaker, unlike Slice 10's non-latching budget.
    std::this_thread::sleep_for(2200ms);
    REQUIRE(pool.supervise_once().code == ErrorCode::resource_limit);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// The storm guard does not interfere with an otherwise healthy child.
TEST_CASE("ProcessPool storm guard preserves a healthy child",
          "[process][pool][contract]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice12-healthy"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec}, RestartStormGuard{2, 2000ms});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto handle = pool.slot_handle(0);
    REQUIRE(handle.has_value());
    const auto first_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(first_child.has_value());
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    REQUIRE(pool.is_current(*handle));
    REQUIRE(slice03::find_live_child(cleanup.before, spec.executable) == first_child);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Slice 12 positive rolling-window contract: two deaths separated by a
// completed window are *not* a storm. The first must expire from the crash
// history; the pool stays live and can replace the second genuinely dead child.
TEST_CASE("ProcessPool storm guard expires older crashes without tripping",
          "[process][pool][contract]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice12-window-expiry"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec}, RestartStormGuard{2, 80ms});
    REQUIRE(pool.start().code == ErrorCode::none);

    const auto first = pool.slot_handle(0);
    REQUIRE(first.has_value());
    const auto child1 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child1.has_value());
    slice10_kill_and_observe(pool, *first, *child1);
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    const auto second = pool.slot_handle(0);
    REQUIRE(second.has_value());
    const auto child2 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child2.has_value());
    REQUIRE(*child2 != *child1);

    std::this_thread::sleep_for(150ms); // Expire the original 80ms window.
    slice10_kill_and_observe(pool, *second, *child2);
    REQUIRE(pool.supervise_once().code == ErrorCode::none);
    const auto child3 = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child3.has_value());
    REQUIRE(*child3 != *child2);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Slice 13 RED, shutdown-wins ordering: the caller has queued a supervision
// tick on another thread, but the explicit shutdown completes before that
// tick enters ProcessPool. The tick may not report success as though the pool
// were still active. This deterministic interleaving is the first lifecycle
// race contract; genuinely overlapping operations need separate TSAN/stress
// verification in Slice 13 GREEN/REFACTOR.
//
// This case observes a real SIGKILL child exit before queuing the tick. Without
// shutdown, the tick would be eligible to restart the child (Slice 09).
// A plain success-returning supervise_once() with an empty workers_ vector is
// deliberately insufficient. No production fix is present in this RED archive.
TEST_CASE("ProcessPool rejects a queued restart tick after shutdown wins",
          "[process][pool][contract]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice13-shutdown-wins"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto old_handle = pool.slot_handle(0);
    REQUIRE(old_handle.has_value());
    const auto old_pid = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(old_pid.has_value());
    slice10_kill_and_observe(pool, *old_handle, *old_pid);

    std::atomic<bool> enter_supervision{false};
    Status tick_result{};
    std::thread queued_tick([&] {
        while (!enter_supervision.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        tick_result = pool.supervise_once();
    });

    // Establish a real happens-before ordering without unsynchronized reads
    // of ProcessPool internals. This is a queued competing tick, not two
    // concurrent accesses to the current (as-yet non-thread-safe) pool.
    const auto stopped = pool.shutdown();
    enter_supervision.store(true, std::memory_order_release);
    queued_tick.join();
    REQUIRE(stopped.code == ErrorCode::none);

    // Intended runtime RED: old supervise_once() ignores the stopped state
    // and returns ErrorCode::none (0) rather than invalid_configuration (1).
    REQUIRE(tick_result.code == ErrorCode::invalid_configuration);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    REQUIRE(!pool.is_current(*old_handle));
}


// Slice 13 concurrent lifecycle refinement.  A second start while the pool
// owns a child must fail without creating an untracked duplicate child.
TEST_CASE("ProcessPool refuses duplicate start without losing child ownership",
          "[process][pool][contract]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice13-duplicate-start"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto current = pool.slot_handle(0);
    REQUIRE(current.has_value());
    const auto child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child.has_value());

    REQUIRE(pool.start().code == ErrorCode::invalid_configuration);
    REQUIRE(pool.is_current(*current));
    REQUIRE(slice03::find_live_child(cleanup.before, spec.executable) == child);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
}

// An actual overlap rather than merely the ordered shutdown-wins case above.
// A real killed child makes the supervision tick eligible to spawn a replacement.
// Either operation may acquire the lifecycle lock first, but the eventual
// shutdown must reap whichever child was owned, without resurrection/leaks.
TEST_CASE("ProcessPool serializes overlapping shutdown and crash supervision",
          "[process][pool][contract]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice13-overlap"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto old_handle = pool.slot_handle(0);
    REQUIRE(old_handle.has_value());
    const auto victim = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(victim.has_value());
    slice10_kill_and_observe(pool, *old_handle, *victim);

    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    Status stopped, supervised;
    std::thread supervisor([&] {
        ready.fetch_add(1, std::memory_order_release);
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        supervised = pool.supervise_once();
    });
    std::thread stopper([&] {
        ready.fetch_add(1, std::memory_order_release);
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        stopped = pool.shutdown();
    });
    while (ready.load(std::memory_order_acquire) != 2) std::this_thread::yield();
    go.store(true, std::memory_order_release);
    supervisor.join();
    stopper.join();

    REQUIRE(stopped.code == ErrorCode::none);
    REQUIRE((supervised.code == ErrorCode::none ||
             supervised.code == ErrorCode::invalid_configuration));
    REQUIRE(!pool.slot_handle(0).has_value());
    REQUIRE(!pool.is_current(*old_handle));
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    REQUIRE(pool.supervise_once().code == ErrorCode::invalid_configuration);
}

// Read-only handle queries may overlap lifecycle transitions. A synchronization
// barrier for *the test* does not protect ProcessPool's internal state; its
// own synchronization is required to pass data-race analysis.
TEST_CASE("ProcessPool permits handle queries across shutdown and new start",
          "[process][pool][contract]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice13-concurrent-reads"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;

    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto old_handle = pool.slot_handle(0);
    REQUIRE(old_handle.has_value());
    std::atomic<bool> stop_reads{false};
    std::atomic<std::size_t> checks{0};
    std::thread reader([&] {
        while (!stop_reads.load(std::memory_order_acquire)) {
            (void)pool.slot_handle(0);
            (void)pool.is_current(*old_handle);
            (void)pool.unexpected_exit(*old_handle);
            checks.fetch_add(1, std::memory_order_relaxed);
        }
    });
    while (checks.load(std::memory_order_acquire) == 0) std::this_thread::yield();
    const auto stopped = pool.shutdown();
    const auto restarted = pool.start();
    stop_reads.store(true, std::memory_order_release);
    reader.join();

    REQUIRE(stopped.code == ErrorCode::none);
    REQUIRE(restarted.code == ErrorCode::none);
    REQUIRE(!pool.is_current(*old_handle));
    REQUIRE(checks.load(std::memory_order_relaxed) > 0);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
}

// Slice 14 contract: a running logical Supervisor worker drives real periodic
// supervision after SIGKILL, without a test-driven pool tick. Original RED
// scaffold returned success without scheduling; the missing replacement PID
// was proven as a real Catch2 behavioral RED on the maintainer host.
TEST_CASE("Logical Supervisor integration automatically recovers a dead ProcessPool child",
          "[process][pool][contract][supervisor]") {
    using namespace std::chrono_literals;
    Workers::runtime::Supervisor logical_supervisor;
    const auto logical_worker = logical_supervisor.attach_worker(logical_supervisor.root());
    REQUIRE(logical_worker.has_value());
    REQUIRE(logical_supervisor.start_worker(*logical_worker));

    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice14-supervisor"};
    spec.startup_timeout = 2500ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto old_handle = pool.slot_handle(0);
    REQUIRE(old_handle.has_value());
    const auto old_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(old_child.has_value());

    Workers::runtime::ProcessPoolSupervisor adapter(logical_supervisor, *logical_worker, pool, 10ms);
    REQUIRE(adapter.start().code == ErrorCode::none);
    REQUIRE(::kill(*old_child, SIGKILL) == 0);

    std::optional<pid_t> replacement;
    // The full READY handshake is part of a successful replacement and may
    // legitimately take up to startup_timeout. The old 750 ms observation
    // bound was shorter than the fixture's own 1000 ms startup timeout, and
    // could reject a healthy supervisor on a contended coverage host.
    const auto deadline = std::chrono::steady_clock::now() + spec.startup_timeout + 2000ms;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto candidate = slice03::find_live_child(cleanup.before, spec.executable);
        // An OS PID alone can appear before ProcessWorker::start() has
        // completed READY. Require a replaced slot generation as well.
        if (candidate && *candidate != *old_child && !pool.is_current(*old_handle)) {
            replacement = candidate;
            break;
        }
        std::this_thread::sleep_for(10ms);
    }
    // Catch2 only displays these scoped diagnostics when an assertion fails;
    // keep the INFO objects alive through REQUIRE (not inside a prior if).
    INFO("logical worker live: " << logical_supervisor.is_worker_live(*logical_worker));
    INFO("old slot handle still current: " << pool.is_current(*old_handle));
    const auto old_exit = pool.unexpected_exit(*old_handle);
    INFO("old child has observed exit record: " << old_exit.has_value());
    REQUIRE(replacement.has_value());  // still requires a genuine OS replacement
    REQUIRE(!pool.is_current(*old_handle));
    REQUIRE(adapter.stop().code == ErrorCode::none);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}


// Regression: a healthy automatic restart may take longer than the old
// 750 ms test deadline while the replacement is still completing READY.
// This is an actual OS-child + handshake contract, not a Status-only test.
TEST_CASE("ProcessPoolSupervisor recovers a child with a delayed READY handshake",
          "[process][pool][contract][supervisor]") {
    using namespace std::chrono_literals;
    Workers::runtime::Supervisor logical;
    const auto worker = logical.attach_worker(logical.root());
    REQUIRE(worker.has_value());
    REQUIRE(logical.start_worker(*worker));

    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"delayed-ready"};
    spec.startup_timeout = 3500ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto old_handle = pool.slot_handle(0);
    REQUIRE(old_handle.has_value());
    const auto old_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(old_child.has_value());

    Workers::runtime::ProcessPoolSupervisor adapter(logical, *worker, pool, 850ms);
    REQUIRE(adapter.start().code == ErrorCode::none);
    REQUIRE(::kill(*old_child, SIGKILL) == 0);
    std::optional<pid_t> replacement;
    const auto deadline = std::chrono::steady_clock::now() + 4500ms;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto candidate = slice03::find_live_child(cleanup.before, spec.executable);
        // An OS PID alone can appear before ProcessWorker::start() has
        // completed READY. Require a replaced slot generation as well.
        if (candidate && *candidate != *old_child && !pool.is_current(*old_handle)) {
            replacement = candidate;
            break;
        }
        std::this_thread::sleep_for(10ms);
    }
    REQUIRE(replacement.has_value());
    REQUIRE(!pool.is_current(*old_handle));
    REQUIRE(::kill(*replacement, 0) == 0);
    REQUIRE(adapter.stop().code == ErrorCode::none);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Slice 14 additional RED: an adapter must not silently report successful
// monitoring of a logical worker that is not running, an inactive ProcessPool,
// or a nonpositive tick period. No timing or scheduler mock is involved.
TEST_CASE("ProcessPoolSupervisor rejects invalid lifecycle preconditions",
          "[process][pool][contract][supervisor]") {
    using namespace std::chrono_literals;
    Workers::runtime::Supervisor logical;
    const auto worker = logical.attach_worker(logical.root());
    REQUIRE(worker.has_value());
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice14-preconditions"};
    spec.startup_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    Workers::runtime::ProcessPoolSupervisor adapter(logical, *worker, pool, 10ms);
    REQUIRE(adapter.start().code == ErrorCode::invalid_configuration);
    REQUIRE(logical.start_worker(*worker));
    REQUIRE(adapter.start().code == ErrorCode::invalid_configuration);
    REQUIRE(pool.start().code == ErrorCode::none);
    Workers::runtime::ProcessPoolSupervisor invalid_interval(logical, *worker, pool, 0ms);
    REQUIRE(invalid_interval.start().code == ErrorCode::invalid_configuration);
    REQUIRE(invalid_interval.stop().code == ErrorCode::none);
    REQUIRE(adapter.stop().code == ErrorCode::none);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Stopping an adapter must join its scheduler: after stop returns, there may
// be no asynchronous restart of a subsequently killed child. This is stronger
// than an inert, success-only stop() stub because start() must first be active.
TEST_CASE("ProcessPoolSupervisor stop prevents further automatic restarts",
          "[process][pool][contract][supervisor]") {
    using namespace std::chrono_literals;
    Workers::runtime::Supervisor logical;
    const auto worker = logical.attach_worker(logical.root());
    REQUIRE(worker.has_value());
    REQUIRE(logical.start_worker(*worker));
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice14-stop"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child.has_value());
    Workers::runtime::ProcessPoolSupervisor adapter(logical, *worker, pool, 10ms);
    REQUIRE(adapter.start().code == ErrorCode::none);
    REQUIRE(adapter.start().code == ErrorCode::invalid_configuration);
    REQUIRE(adapter.stop().code == ErrorCode::none);
    REQUIRE(adapter.stop().code == ErrorCode::none);
    REQUIRE(::kill(*child, SIGKILL) == 0);
    std::this_thread::sleep_for(60ms);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// A terminal logical worker must never continue performing OS restarts.
TEST_CASE("ProcessPoolSupervisor respects a stopped logical worker",
          "[process][pool][contract][supervisor]") {
    using namespace std::chrono_literals;
    Workers::runtime::Supervisor logical;
    const auto worker = logical.attach_worker(logical.root());
    REQUIRE(worker.has_value());
    REQUIRE(logical.start_worker(*worker));
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice14-logical-stop"};
    spec.startup_timeout = 1000ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    REQUIRE(pool.start().code == ErrorCode::none);
    const auto child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child.has_value());
    Workers::runtime::ProcessPoolSupervisor adapter(logical, *worker, pool, 10ms);
    REQUIRE(adapter.start().code == ErrorCode::none);
    REQUIRE(logical.stop_worker(*worker));
    std::this_thread::sleep_for(30ms);
    REQUIRE(::kill(*child, SIGKILL) == 0);
    std::this_thread::sleep_for(50ms);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    REQUIRE(adapter.stop().code == ErrorCode::none);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Regression for Slice 14 Linux procfs observation: the thread-group leader's
// children list may exist and be empty while a monitor thread owns the actual
// newly spawned child. A complete observer must inspect PPid across all tasks.
// Synthetic procfs makes this RED reproducible even on Linux kernels that
// omit the per-thread `children` file entirely.
TEST_CASE("ProcessPool child observer finds a thread-owned child despite an empty leader list",
          "[process][pool][contract][supervisor]") {
    std::string template_path =
        (std::filesystem::temp_directory_path() / "workers-proc-observer-XXXXXX").string();
    std::vector<char> temp_path(template_path.begin(), template_path.end());
    temp_path.push_back('\0');
    char* directory = ::mkdtemp(temp_path.data());
    REQUIRE(directory != nullptr);
    struct ProcCleanup final {
        std::filesystem::path path;
        ~ProcCleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{directory};

    const auto parent = ::getpid();
    const auto proc_root = cleanup.path;
    std::filesystem::create_directories(proc_root / "self/task" /
                                        std::to_string(parent));
    // This is the deceptive, present-but-incomplete main thread file.
    std::ofstream(proc_root / "self/task" / std::to_string(parent) / "children") << "";
    std::filesystem::create_directories(proc_root / "707001");
    std::filesystem::create_directories(proc_root / "707002");
    std::ofstream(proc_root / "707001/status") << "Name:\tchild\nPPid:\t" << parent << "\n";
    std::ofstream(proc_root / "707002/status") << "Name:\tother\nPPid:\t" << (parent + 1) << "\n";

    const auto children = slice03::child_pids_from_proc(proc_root, parent);
    REQUIRE(children.contains(707001));
    REQUIRE(!children.contains(707002));
}

TEST_CASE("ProcessPool observer detects child spawned from a background thread",
          "[process][pool][contract][supervisor]") {
    using namespace std::chrono_literals;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice14-thread-owner"};
    spec.startup_timeout = 1500ms;
    slice03::ChildCleanup cleanup(spec.executable);
    auto worker = std::make_unique<ProcessWorker>(spec);
    Status started;
    std::thread starter([&] { started = worker->start(); });
    starter.join();
    REQUIRE(started.code == ErrorCode::none);
    const auto pid = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(pid.has_value());
    REQUIRE(::kill(*pid, 0) == 0);
    REQUIRE(worker->shutdown().code == ErrorCode::none);
}

// Slice 15 RED (capability gate): a domain with NO process_spawn capability
// must not be able to launch a real OS process via logical admission.
// The compiled RED scaffold currently forwards directly to ProcessPool::start,
// which improperly spawns a child. The process observation, not a missing API
// or a mere Status value, is the intended failing assertion.
TEST_CASE("ProcessPool admission refuses real child spawn without process capability",
          "[process][pool][domain][admission][contract]") {
    using Workers::runtime::DomainTree;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::ProcessPoolAdmission;

    DomainTree tree;
    const auto restricted = tree.create_child(tree.root(), CapabilitySet::of({}));
    REQUIRE(restricted.has_value());
    const auto worker = tree.attach_worker(*restricted);
    REQUIRE(worker.has_value());

    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice15-deny-capability"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *restricted, *worker, pool);
    const auto result = admission.start();
    const auto unauthorized_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(!unauthorized_child.has_value());  // fail-closed admission
    REQUIRE(result.code == ErrorCode::invalid_configuration);
}

// Slice 15 RED (ownership gate): possessing process_spawn authority is not
// enough. A worker attached to one logical domain must not use a different
// capable domain as its execution authority. No process may be spawned.
TEST_CASE("ProcessPool admission refuses cross-domain worker ownership",
          "[process][pool][domain][admission][contract]") {
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;

    DomainTree tree;
    const auto allowed = CapabilitySet::of({Capability::process_spawn});
    const auto owner_domain = tree.create_child(tree.root(), allowed);
    const auto alien_domain = tree.create_child(tree.root(), allowed);
    REQUIRE(owner_domain.has_value());
    REQUIRE(alien_domain.has_value());
    const auto owner_worker = tree.attach_worker(*owner_domain);
    REQUIRE(owner_worker.has_value());
    REQUIRE(tree.effective_capabilities(*alien_domain)->contains(Capability::process_spawn));

    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice15-deny-ownership"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *alien_domain, *owner_worker, pool);
    const auto result = admission.start();
    const auto unauthorized_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(!unauthorized_child.has_value());  // fail-closed admission
    REQUIRE(result.code == ErrorCode::invalid_configuration);
}

// GREEN-path regression: an explicitly delegated capability and a live worker
// owned by the same domain must permit an actual OS child to start. A blanket
// deny implementation would fail here.
TEST_CASE("ProcessPool admission starts real child for authorized owner",
          "[process][pool][domain][admission][contract]") {
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;

    DomainTree tree;
    const auto allowed = tree.create_child(tree.root(), CapabilitySet::of({Capability::process_spawn}));
    REQUIRE(allowed.has_value());
    const auto worker = tree.attach_worker(*allowed);
    REQUIRE(worker.has_value());
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice15-authorized"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *allowed, *worker, pool);
    REQUIRE(admission.start().code == ErrorCode::none);
    const auto permitted_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(permitted_child.has_value());
    REQUIRE(::kill(*permitted_child, 0) == 0);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}

// Fail closed for a handle from another tree even if that tree's worker and
// this tree's domain are both individually capable and live.
TEST_CASE("ProcessPool admission rejects foreign-tree worker handles",
          "[process][pool][domain][admission][contract]") {
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;

    DomainTree tree;
    DomainTree foreign_tree;
    const auto rights = CapabilitySet::of({Capability::process_spawn});
    const auto domain = tree.create_child(tree.root(), rights);
    const auto foreign_domain = foreign_tree.create_child(foreign_tree.root(), rights);
    REQUIRE(domain.has_value());
    REQUIRE(foreign_domain.has_value());
    const auto worker = foreign_tree.attach_worker(*foreign_domain);
    REQUIRE(worker.has_value());
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice15-foreign-tree"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *domain, *worker, pool);
    REQUIRE(admission.start().code == ErrorCode::invalid_configuration);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
}

// A stopped DomainTree subtree must not authorize further process startup,
// even if the caller retained previously valid generation-aware handles.
TEST_CASE("ProcessPool admission rejects stopped domain and stale worker",
          "[process][pool][domain][admission][contract]") {
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;

    DomainTree tree;
    const auto rights = CapabilitySet::of({Capability::process_spawn});
    const auto old_domain = tree.create_child(tree.root(), rights);
    const auto surviving_domain = tree.create_child(tree.root(), rights);
    REQUIRE(old_domain.has_value());
    REQUIRE(surviving_domain.has_value());
    const auto old_worker = tree.attach_worker(*old_domain);
    REQUIRE(old_worker.has_value());
    REQUIRE(tree.stop_subtree(*old_domain));
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice15-stale"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission stale_domain(tree, *old_domain, *old_worker, pool);
    REQUIRE(stale_domain.start().code == ErrorCode::invalid_configuration);
    ProcessPoolAdmission stale_worker(tree, *surviving_domain, *old_worker, pool);
    REQUIRE(stale_worker.start().code == ErrorCode::invalid_configuration);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
}

// Slice 16 RED: real end-to-end admission + automatic crash replacement +
// ancestry teardown. A logical DomainTree stop alone leaves the OS child alive.
// The dedicated lifecycle coordinator must synchronously stop the monitor,
// terminate and REAP the replacement, then invalidate the subtree. This
// cannot pass via a success-only status or a domain-handle-only operation.
TEST_CASE("ProcessPool domain subtree teardown stops and reaps a supervised replacement",
          "[process][pool][domain][lifecycle][contract]") {
    using namespace std::chrono_literals;
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;
    using Workers::runtime::ProcessPoolDomainLifecycle;
    using Workers::runtime::ProcessPoolSupervisor;
    using Workers::runtime::Supervisor;

    DomainTree tree;
    const auto rights = CapabilitySet::of({Capability::process_spawn});
    const auto parent = tree.create_child(tree.root(),
        CapabilitySet::of({Capability::create_domain, Capability::process_spawn}));
    REQUIRE(parent.has_value());
    const auto leaf = tree.create_child(*parent, rights);
    REQUIRE(leaf.has_value());
    const auto owner = tree.attach_worker(*leaf);
    REQUIRE(owner.has_value());

    Supervisor logical;
    const auto logical_worker = logical.attach_worker(logical.root());
    REQUIRE(logical_worker.has_value());
    REQUIRE(logical.start_worker(*logical_worker));

    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "slice16-subtree"};
    spec.startup_timeout = 2000ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *leaf, *owner, pool);
    ProcessPoolSupervisor monitor(logical, *logical_worker, pool, 10ms);
    ProcessPoolDomainLifecycle lifecycle(tree, *parent, admission, monitor, pool);

    REQUIRE(lifecycle.start().code == ErrorCode::none);
    const auto before_handle = pool.slot_handle(0);
    REQUIRE(before_handle.has_value());
    const auto first_child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(first_child.has_value());
    REQUIRE(monitor.start().code == ErrorCode::none);
    REQUIRE(::kill(*first_child, SIGKILL) == 0);

    std::optional<pid_t> replacement;
    const auto deadline = std::chrono::steady_clock::now() + spec.startup_timeout + 2000ms;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto candidate = slice03::find_live_child(cleanup.before, spec.executable);
        if (candidate && *candidate != *first_child && !pool.is_current(*before_handle)) {
            replacement = candidate;
            break;
        }
        std::this_thread::sleep_for(10ms);
    }
    REQUIRE(replacement.has_value());
    REQUIRE(::kill(*replacement, 0) == 0);

    REQUIRE(lifecycle.stop_subtree().code == ErrorCode::none);
    REQUIRE(!tree.is_live(*parent));
    REQUIRE(!tree.is_live(*leaf));
    REQUIRE(!tree.is_worker_live(*owner));

    int status = 0;
    errno = 0;
    const pid_t waited = ::waitpid(*replacement, &status, WNOHANG);
    // RED: the scaffold has invalidated the logical domain, but its OS child
    // is still running (waited == 0). GREEN must stop and reap it synchronously.
    REQUIRE(waited == -1);
    REQUIRE(errno == ECHILD);
    REQUIRE(!pool.slot_handle(0).has_value());
    REQUIRE(admission.start().code == ErrorCode::invalid_configuration);
}


// Slice 16 admission/teardown race: if an authorized admission is already
// starting a child (READY is deliberately delayed), teardown must wait for it,
// stop the resulting child, and reap it before the operation returns.
// This also rejects future startup through the SAME admission facade.
TEST_CASE("ProcessPool subtree teardown drains a concurrent in-flight admission",
          "[process][pool][domain][lifecycle][contract]") {
    using namespace std::chrono_literals;
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;
    using Workers::runtime::ProcessPoolDomainLifecycle;
    using Workers::runtime::ProcessPoolSupervisor;
    using Workers::runtime::Supervisor;

    DomainTree tree;
    const auto rights = CapabilitySet::of({Capability::process_spawn});
    const auto domain = tree.create_child(tree.root(), rights);
    REQUIRE(domain.has_value());
    const auto owner = tree.attach_worker(*domain);
    REQUIRE(owner.has_value());
    Supervisor logical;
    const auto logical_worker = logical.attach_worker(logical.root());
    REQUIRE(logical_worker.has_value());
    REQUIRE(logical.start_worker(*logical_worker));

    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"delayed-ready"};
    spec.startup_timeout = 2500ms;
    spec.shutdown_timeout = 1000ms;
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *domain, *owner, pool);
    ProcessPoolSupervisor monitor(logical, *logical_worker, pool, 10ms);
    ProcessPoolDomainLifecycle lifecycle(tree, *domain, admission, monitor, pool);

    std::atomic<int> start_code{-1};
    std::jthread starter([&] {
        start_code.store(static_cast<int>(admission.start().code));
    });
    std::optional<pid_t> child;
    const auto deadline = std::chrono::steady_clock::now() + 2000ms;
    while (std::chrono::steady_clock::now() < deadline) {
        child = slice03::find_live_child(cleanup.before, spec.executable);
        if (child) break;
        std::this_thread::sleep_for(10ms);
    }
    REQUIRE(child.has_value());
    REQUIRE(lifecycle.stop_subtree().code == ErrorCode::none);
    starter.join();
    REQUIRE(start_code.load() == static_cast<int>(ErrorCode::none));
    errno = 0;
    int exit_status = 0;
    REQUIRE(::waitpid(*child, &exit_status, WNOHANG) == -1);
    REQUIRE(errno == ECHILD);
    REQUIRE(admission.start().code == ErrorCode::invalid_configuration);
    REQUIRE(lifecycle.start().code == ErrorCode::invalid_configuration);
    REQUIRE(!tree.is_live(*domain));
}

// A second teardown cannot bring back a stopped subtree. The initial
// teardown must still reap the child and revoke admission permanently.
TEST_CASE("ProcessPool domain teardown denies admission and repeat teardown",
          "[process][pool][domain][lifecycle][contract]") {
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;
    using Workers::runtime::ProcessPoolDomainLifecycle;
    using Workers::runtime::ProcessPoolSupervisor;
    using Workers::runtime::Supervisor;
    DomainTree tree;
    const auto domain = tree.create_child(tree.root(), CapabilitySet::of({Capability::process_spawn}));
    REQUIRE(domain.has_value());
    const auto worker = tree.attach_worker(*domain);
    REQUIRE(worker.has_value());
    Supervisor logical;
    const auto logical_worker = logical.attach_worker(logical.root());
    REQUIRE(logical_worker.has_value());
    REQUIRE(logical.start_worker(*logical_worker));
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "s16-repeat"};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *domain, *worker, pool);
    ProcessPoolSupervisor monitor(logical, *logical_worker, pool);
    ProcessPoolDomainLifecycle lifecycle(tree, *domain, admission, monitor, pool);
    REQUIRE(lifecycle.start().code == ErrorCode::none);
    const auto child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child.has_value());
    REQUIRE(lifecycle.stop_subtree().code == ErrorCode::none);
    REQUIRE(lifecycle.stop_subtree().code == ErrorCode::invalid_configuration);
    REQUIRE(lifecycle.start().code == ErrorCode::invalid_configuration);
    int status = 0;
    errno = 0;
    REQUIRE(::waitpid(*child, &status, WNOHANG) == -1);
    REQUIRE(errno == ECHILD);
}


// A coordinator for a sibling/unrelated subtree must not accidentally borrow
// a process-capable admission binding, spawn a child, or tear down that sibling.
TEST_CASE("ProcessPool domain lifecycle denies a mismatched subtree binding",
          "[process][pool][domain][lifecycle][contract]") {
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;
    using Workers::runtime::ProcessPoolDomainLifecycle;
    using Workers::runtime::ProcessPoolSupervisor;
    using Workers::runtime::Supervisor;
    DomainTree tree;
    const auto grant = CapabilitySet::of({Capability::process_spawn});
    const auto owner_domain = tree.create_child(tree.root(), grant);
    const auto unrelated = tree.create_child(tree.root(), grant);
    REQUIRE(owner_domain.has_value());
    REQUIRE(unrelated.has_value());
    const auto owner = tree.attach_worker(*owner_domain);
    REQUIRE(owner.has_value());
    Supervisor logical;
    const auto logical_worker = logical.attach_worker(logical.root());
    REQUIRE(logical_worker.has_value());
    REQUIRE(logical.start_worker(*logical_worker));
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "s16-mismatch"};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *owner_domain, *owner, pool);
    ProcessPoolSupervisor monitor(logical, *logical_worker, pool);
    ProcessPoolDomainLifecycle lifecycle(tree, *unrelated, admission, monitor, pool);
    REQUIRE(lifecycle.start().code == ErrorCode::invalid_configuration);
    REQUIRE(!slice03::find_live_child(cleanup.before, spec.executable).has_value());
    REQUIRE(tree.is_live(*unrelated));
    REQUIRE(tree.is_live(*owner_domain));
}

TEST_CASE("ProcessPool domain lifecycle does not tear down an unrelated binding",
          "[process][pool][domain][lifecycle][contract]") {
    using Workers::runtime::Capability;
    using Workers::runtime::CapabilitySet;
    using Workers::runtime::DomainTree;
    using Workers::runtime::ProcessPoolAdmission;
    using Workers::runtime::ProcessPoolDomainLifecycle;
    using Workers::runtime::ProcessPoolSupervisor;
    using Workers::runtime::Supervisor;
    DomainTree tree;
    const auto grant = CapabilitySet::of({Capability::process_spawn});
    const auto owner_domain = tree.create_child(tree.root(), grant);
    const auto unrelated = tree.create_child(tree.root(), grant);
    REQUIRE(owner_domain.has_value());
    REQUIRE(unrelated.has_value());
    const auto owner = tree.attach_worker(*owner_domain);
    REQUIRE(owner.has_value());
    Supervisor logical;
    const auto logical_worker = logical.attach_worker(logical.root());
    REQUIRE(logical_worker.has_value());
    REQUIRE(logical.start_worker(*logical_worker));
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = ECHO_CHILD_PATH;
    spec.arguments = {"echo", "s16-keep-child"};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    ProcessPoolAdmission admission(tree, *owner_domain, *owner, pool);
    ProcessPoolSupervisor monitor(logical, *logical_worker, pool);
    ProcessPoolDomainLifecycle lifecycle(tree, *unrelated, admission, monitor, pool);
    REQUIRE(admission.start().code == ErrorCode::none);
    const auto child = slice03::find_live_child(cleanup.before, spec.executable);
    REQUIRE(child.has_value());
    REQUIRE(lifecycle.stop_subtree().code == ErrorCode::invalid_configuration);
    REQUIRE(tree.is_live(*unrelated));
    REQUIRE(tree.is_live(*owner_domain));
    REQUIRE(::kill(*child, 0) == 0);
    REQUIRE(pool.shutdown().code == ErrorCode::none);
}
