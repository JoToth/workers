#include <Workers/process/process_worker.hpp>
#include <Workers/process/process_pool.hpp>
int main() {
    using namespace Workers::process;
    ProcessWorker worker(ProcessSpec{});
    if (worker.state() != State::created) return 1;
    if (worker.start().code != ErrorCode::invalid_configuration) return 2;
    ProcessPool pool({});
    if (pool.start().code != ErrorCode::invalid_configuration) return 3;
    return 0;
}
