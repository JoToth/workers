// Independent static payload: no Workers linkage or parent attestation trust.
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <unistd.h>

int main(int argc, char** argv) {
  if (argc != 5) return 1;
  const int socket = std::atoi(argv[1]);
  const int pipe = std::atoi(argv[2]);
  const int extra = std::atoi(argv[3]);
  const bool private_root = std::atoi(argv[4]) != 0;
  for (int fd = 3; fd < 256; ++fd) {
    errno = 0;
    const int flags = ::fcntl(fd, F_GETFD);
    if (fd == socket || fd == pipe || fd == extra) {
      if (flags != 0) return 2;
    } else if (flags != -1 || errno != EBADF) return 3;
  }
  if (::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) return 4;
  errno = 0;
  if (::syscall(SYS_getppid) != -1 || errno != EPERM) return 5;
  if (private_root) {
    if (::getpid() != 1 || ::access("/etc/passwd", F_OK) == 0 ||
        ::access("/proc/self", F_OK) == 0) return 6;
    // New network namespace has no configured IPv4 interfaces. The inherited
    // UNIX socket must still function; no filesystem socket path is needed.
    const int net = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (net < 0) return 7;
    char interfaces[1024]{};
    ifconf config{};
    config.ifc_len = sizeof(interfaces);
    config.ifc_buf = interfaces;
    const int result = ::ioctl(net, SIOCGIFCONF, &config);
    ::close(net);
    if (result != 0 || config.ifc_len != 0) return 8;
  }
  char value{};
  if (::read(pipe, &value, 1) != 1 || value != 'P') return 9;
  if (::read(pipe, &value, 1) != 0) return 10; // no hidden writer in wrapper
  if (::read(socket, &value, 1) != 1 || value != 'S') return 11;
  if (extra >= 0 && (::write(extra, "X", 1) != 1)) return 12;
  if (::write(socket, "OK", 2) != 2) return 13;
  ::close(socket);
  ::close(pipe);
  if (extra >= 0) ::close(extra);
  // EOF must be observable while the payload (and PID wrapper) is alive.
  ::sleep(5);
  return 0;
}
