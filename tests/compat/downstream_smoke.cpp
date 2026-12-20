#include <Workers/queue/mpmc_queue.hpp>
#include <Workers/worker/thread_pool.hpp>
#include <Workers/multinode/registry.hpp>
#include <Workers/multinode/options.hpp>
#include <atomic>
#include <stop_token>
#include <thread>
#include <chrono>
int main() {
    Workers::Queue::BlockingQueue<int> queue;
    if (!queue.push(42)) return 1;
    int value = 0;
    if (queue.pop(std::stop_token{}, value) != Workers::Queue::PopResult::ok || value != 42) return 2;
    Workers::Multinode::Registry registry;
    Workers::Multinode::register_builtin_connectors(registry);
    std::atomic<int> done{0};
    {
        Workers::Worker::ThreadPool pool;
        if (!pool.submit([&done]{ done.fetch_add(1); })) return 3;
        for (int i=0; i<1000 && done.load()!=1; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        pool.close();
    }
    if (done.load() != 1) return 4;
    return 0;
}
