// Test-only negative observation controls, not linked to the installed application.
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <string_view>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

extern "C" void __gcov_dump();
extern "C" long __real_syscall(long, ...);
extern "C" long __wrap_syscall(long number, ...) {
  // Only the ordinary, real getppid observation is forwarded. The separate
  // architecture reference models a returning probe, without making that call.
  if (number == SYS_getppid) return __real_syscall(number);
  errno = ENOSYS;
  return -1;
}
extern "C" [[noreturn]] void __real__exit(int);
extern "C" [[noreturn]] void __wrap__exit(int code) {
  // _exit deliberately does not flush gcov. Dump only the negative probe's
  // data in this test executable, before preserving the exact exit status.
  if (code == 55) __gcov_dump();
  __real__exit(code);
}
extern "C" void __real__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode(std::ifstream*, const char*, std::ios_base::openmode);
extern "C" void __wrap__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode(std::ifstream* stream, const char* name, std::ios_base::openmode mode) {
  __real__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode(stream, name, mode);
  if (std::string_view(name) == "/proc/self/cgroup" && stream->is_open()) stream->setstate(std::ios::badbit);
}
namespace { volatile sig_atomic_t fired = 0; void alarm_handler(int) { fired = 1; } }
extern "C" int __real_pause();
extern "C" int __wrap_pause() {
  struct sigaction action{};
  action.sa_handler = alarm_handler;
  if (::sigemptyset(&action.sa_mask) || ::sigaction(SIGALRM, &action, nullptr)) std::exit(92);
  ::alarm(1);
  const int result = __real_pause();
  // A distinct test exit code, never a successful isolation observation.
  std::exit(result == -1 && errno == EINTR && fired ? 91 : 92);
}
