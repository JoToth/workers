// Coverage-only negative observation faults. No policy or enforcement changes.
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>

extern "C" int waitid(idtype_t kind, id_t id, siginfo_t* info, int options) {
  using Wait = int (*)(idtype_t, id_t, siginfo_t*, int);
  static const auto real = reinterpret_cast<Wait>(::dlsym(RTLD_NEXT, "waitid"));
  if (!real) { errno = ENOSYS; return -1; }
  static bool injected = false;
  const char* mode = std::getenv("WORKERS_TEST_OBSERVATION_FAULT");
  if (!injected && mode && kind == P_PID && options == (WEXITED | WNOWAIT | WNOHANG)) {
    const bool retry = std::strcmp(mode, "interrupted") == 0;
    if (retry || std::strcmp(mode, "error") == 0) {
      injected = true;
      constexpr char marker[] = "TEST: observation wait fault injected\n";
      (void)::write(STDERR_FILENO, marker, sizeof(marker) - 1);
      errno = retry ? EINTR : EIO;
      return -1;
    }
  }
  return real(kind, id, info, options);
}
