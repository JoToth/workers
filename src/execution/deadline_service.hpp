#pragma once
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace Workers::execution::detail {
// A lazily started, joined timer. Registrations follow physical task wrappers.
class DeadlineService {
    using Clock = std::chrono::steady_clock;
    struct Entry;
    using Queue = std::multimap<Clock::time_point, std::shared_ptr<Entry>>;
    struct Entry {
        std::function<void()> expire;
        std::optional<Queue::iterator> position;
    };
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        Queue queue;
        bool stopping{};
    };
    struct Registration {
        std::shared_ptr<State> state;
        std::shared_ptr<Entry> entry;
        ~Registration() {
            std::lock_guard lock(state->mutex);
            if (entry->position) {
                state->queue.erase(*entry->position);
                entry->position.reset();
                state->changed.notify_one();
            }
        }
    };
public:
    ~DeadlineService() { shutdown(); }
    // Runtime admission excludes shutdown; multiple contexts can register.
    std::shared_ptr<void> arm(Clock::time_point deadline, std::function<void()> expire) {
        std::lock_guard gate(start_mutex_);
        if (!state_) state_ = std::make_shared<State>();
        if (!thread_.joinable()) thread_ = std::thread([state = state_] { run(*state); });
        auto entry = std::make_shared<Entry>();
        entry->expire = std::move(expire);
        auto registration = std::make_shared<Registration>();
        registration->state = state_;
        registration->entry = entry;
        {
            std::lock_guard lock(state_->mutex);
            entry->position = state_->queue.emplace(deadline, entry);
            state_->changed.notify_one();
        }
        return registration;
    }
    void shutdown() {
        if (!thread_.joinable()) return;
        {
            std::lock_guard lock(state_->mutex);
            state_->stopping = true;
            for (auto& [deadline, entry] : state_->queue) entry->position.reset();
            state_->queue.clear();
            state_->changed.notify_one();
        }
        thread_.join();
    }
private:
    static void run(State& state) {
        std::unique_lock lock(state.mutex);
        while (!state.stopping) {
            if (state.queue.empty()) {
                state.changed.wait(lock);
                continue;
            }
            const auto deadline = state.queue.begin()->first;
            if (Clock::now() < deadline) {
                state.changed.wait_until(lock, deadline);
                continue;
            }
            auto entry = state.queue.begin()->second;
            state.queue.erase(state.queue.begin());
            entry->position.reset();
            lock.unlock();
            // No timer or Runtime mutex is held during user stop callbacks.
            entry->expire();
            lock.lock();
        }
    }
    std::mutex start_mutex_;
    std::shared_ptr<State> state_;
    std::thread thread_;
};
} // namespace Workers::execution::detail
