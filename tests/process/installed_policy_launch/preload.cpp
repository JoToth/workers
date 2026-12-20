// Harmless loader-order fixture: fails if loaded before required policy.
#include <cstdlib>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>
__attribute__((constructor)) static void verify_policy() {
    rlimit limit{};
    if (::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1 ||
        ::getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_max > 64 || limit.rlim_cur > 64)
        ::_exit(41);
    if (::setenv("WORKERS_R04_PRELOAD_OBSERVED", "yes", 1) != 0) ::_exit(42);
}
