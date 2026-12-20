// Inert test child: no privileged operations, no subprocesses.
#include <chrono>
#include <thread>
int main() {
#ifdef WORKERS_TEST_DELAY
  std::this_thread::sleep_for(std::chrono::seconds(7));
#endif
  return 23;
}
