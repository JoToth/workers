#include <atomic>
#include <charconv>
#include <chrono>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <argtree/argtree.hpp>

#include "Workers/worker/thread_pool.hpp"

namespace {

struct cli_state {
  bool verbose = false;
  bool pin_threads = false;
  bool prefer_cache_local = true;
  bool enable_steal = true;
  bool sticky = false;
  std::string_view tasks_value{"32"};
  std::string_view note{};
};

using cli = argtree::cx::schema<cli_state>;

int parse_positive(std::string_view text, int fallback) noexcept {
  int value = fallback;
  const auto* begin = text.data();
  const auto* end = text.data() + text.size();
  auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end || value <= 0) return fallback;
  return value;
}

void set_tasks(cli_state& state, std::string_view value) noexcept {
  state.tasks_value = value;
}

void set_note(cli_state& state, std::string_view value) noexcept {
  state.note = value;
}

void set_no_steal(cli_state& state, std::string_view) noexcept {
  state.enable_steal = false;
}

void run_context(cli_state const&) noexcept {
  const auto id = Workers::Worker::current_worker_id();
  if (id) {
    std::cout << "running inside worker context " << *id << "\n";
  } else {
    std::cout << "not running inside a worker context\n";
  }
}

void run_pool_demo(cli_state const& state) noexcept {
  Workers::Worker::ThreadPoolOptions opt{};
  opt.pin_threads = state.pin_threads;
  opt.prefer_cache_local = state.prefer_cache_local;
  opt.enable_steal = state.enable_steal;

  Workers::Worker::ThreadPool pool{opt};
  const int task_count = parse_positive(state.tasks_value, 32);

  std::atomic<int> completed{0};
  std::mutex log_mutex;
  std::vector<std::string> logs;
  logs.reserve(static_cast<std::size_t>(task_count));

  const auto submit_one = [&](int i) {
    auto task = [&, i] {
      completed.fetch_add(1, std::memory_order_relaxed);
      if (state.verbose) {
        std::ostringstream oss;
        oss << "task=" << i;
        if (!state.note.empty()) oss << " note=" << state.note;
        if (auto id = Workers::Worker::current_worker_id()) {
          oss << " worker=" << *id;
        } else {
          oss << " worker=<none>";
        }
        std::lock_guard<std::mutex> lk(log_mutex);
        logs.push_back(oss.str());
      }
    };

    if (state.sticky) {
      const auto target_index = static_cast<std::size_t>(i) % pool.worker_count();
      const auto handle = pool.try_get_worker(target_index);
      if (!handle || !pool.submit_to(*handle, std::move(task))) {
        std::cerr << "failed to submit sticky task " << i << "\n";
      }
      return;
    }

    if (!pool.submit(std::move(task))) {
      std::cerr << "failed to submit task " << i << "\n";
    }
  };

  for (int i = 0; i < task_count; ++i) {
    submit_one(i);
  }

  pool.close();

  std::cout << "submitted=" << task_count
            << " completed=" << completed.load(std::memory_order_relaxed)
            << " workers=" << pool.worker_count()
            << " sticky=" << (state.sticky ? "true" : "false")
            << " pin_threads=" << (state.pin_threads ? "true" : "false")
            << " enable_steal=" << (state.enable_steal ? "true" : "false")
            << "\n";

  for (const auto& line : logs) {
    std::cout << line << "\n";
  }
}

const auto app = cli::root(
  cli::group_doc("context", "Observe the current worker execution context.",
    cli::terminal_doc("show", "Print the current worker context id, if any.", &run_context)),
  cli::group_doc("pool", "Run small ThreadPool demos without affecting the core library API.",
    cli::terminal_doc("demo", "Submit a burst of demo tasks to the pool.",
      &run_pool_demo,
      cli::flag<&cli_state::verbose>("--verbose", "Print one line per completed task.", "-v"),
      cli::flag<&cli_state::pin_threads>("--pin", "Enable best-effort thread pinning."),
      cli::flag<&cli_state::sticky>("--sticky", "Use sticky submit_to() routing instead of round-robin submit()."),
      cli::custom_option("--tasks", true, &set_tasks, "Number of tasks to submit.", "-t"),
      cli::custom_option("--note", true, &set_note, "Attach a free-form note to verbose log lines."),
      cli::custom_option("--no-steal", false, &set_no_steal, "Disable best-effort work stealing."))));

} // namespace

int main(int argc, char** argv) {
  if (argc == 1) {
    std::cout << "workers_cli\n"
              << "  Try: workers_cli context show\n"
              << "       workers_cli pool demo --tasks 64 --verbose\n"
              << "       workers_cli pool demo --tasks 64 --sticky --pin --no-steal\n";
    return 0;
  }
  return app.run(argc, argv);
}
