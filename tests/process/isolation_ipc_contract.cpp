#include <Workers/Workers.hpp>
#include <cerrno>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <pthread.h>
#include <sys/wait.h>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <iostream>
#include <string_view>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <spawn.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <signal.h>
#include <new>
#include <utility>

namespace { thread_local bool arm_cgroup_allocation=false, fail_cgroup_allocation=false, cgroup_allocation_injected=false; }
void* operator new(std::size_t n) {
    if (std::exchange(fail_cgroup_allocation,false)) { cgroup_allocation_injected=true; throw std::bad_alloc(); }
    if (auto* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }
extern "C" int posix_spawn(pid_t* pid,const char* path,const posix_spawn_file_actions_t* actions,const posix_spawnattr_t* attrs,char* const argv[],char* const env[]) {
    using Fn=int(*)(pid_t*,const char*,const posix_spawn_file_actions_t*,const posix_spawnattr_t*,char* const[],char* const[]);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"posix_spawn"));
    if (!real) std::abort();
    const int result=real(pid,path,actions,attrs,argv,env);
    if (result==0 && std::exchange(arm_cgroup_allocation,false)) fail_cgroup_allocation=true;
    return result;
}
namespace { thread_local int spawn_fault=0; thread_local bool memfd_fault=false; }
extern "C" int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t* a,int fd,int target) noexcept {
    using Fn=int(*)(posix_spawn_file_actions_t*,int,int);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"posix_spawn_file_actions_adddup2"));
    if (!real) std::abort();
    if (spawn_fault==1 && target>=6) { spawn_fault=0; return ENOMEM; }
    return real(a,fd,target);
}
extern "C" int posix_spawnattr_setflags(posix_spawnattr_t* a,short flags) noexcept {
    using Fn=int(*)(posix_spawnattr_t*,short);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"posix_spawnattr_setflags"));
    if (!real) std::abort();
    if (spawn_fault==2) { spawn_fault=0; return EINVAL; }
    return real(a,flags);
}
extern "C" int memfd_create(const char* name,unsigned flags) noexcept {
    using Fn=int(*)(const char*,unsigned);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"memfd_create"));
    if (!real) std::abort();
    if (memfd_fault && std::string_view(name)=="workers-isolation-config") { memfd_fault=false; errno=EMFILE; return -1; }
    return real(name,flags);
}
// Only the post-exec evidence probe is faulted; cleanup uses real waitid.
namespace { thread_local bool evidence_fault=false; thread_local bool evidence_injected=false; }
extern "C" int poll(struct pollfd* fds,nfds_t count,int timeout) {
    using Fn=int(*)(struct pollfd*,nfds_t,int);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"poll"));
    if (!real) std::abort();
    if (evidence_fault && count==1 && timeout==20 && fds[0].events==POLLIN)
        return real(fds,count,3000);
    return real(fds,count,timeout);
}
extern "C" int waitid(idtype_t type,id_t id,siginfo_t* info,int options) {
    using Fn=int(*)(idtype_t,id_t,siginfo_t*,int);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"waitid"));
    if (!real) std::abort();
    if (evidence_fault && type==P_PIDFD && options==(WEXITED|WNOWAIT|WNOHANG)) {
        evidence_fault=false; evidence_injected=true; errno=EIO; return -1;
    }
    return real(type,id,info,options);
}
using namespace Workers;
using R = IsolationRestriction;
using S = IsolationLaunchStatus;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(std::to_string(__LINE__) + ": " #x); } while (false)
struct Fd {
  int fd;
  explicit Fd(int n) : fd(n) { CHECK(fd >= 0); }
  ~Fd() { close(); }
  void close() { if (fd >= 0) ::close(fd); fd = -1; }
  Fd(const Fd&) = delete;
};
static std::size_t fd_count() {
  return std::distance(std::filesystem::directory_iterator("/proc/self/fd"),
                       std::filesystem::directory_iterator{});
}
static auto domain(Supervisor& supervisor, runtime::DomainHandle parent) {
  auto result = supervisor.create_domain(parent, runtime::CapabilitySet::of({runtime::Capability::create_domain}));
  CHECK(result && supervisor.start_domain(*result));
  return *result;
}
static IsolationPolicy base_policy() {
  IsolationPolicy p;
  p.deny_syscall(SYS_getppid, EPERM);
  p.require(R::close_inherited_fds);
  return p;
}
static void rejected(Isolation& isolation, runtime::DomainHandle d, const IsolationPolicy& p,
                     const LaunchOptions& options, S expected = S::denied) {
  const auto count = fd_count();
  auto result = isolation.launch(d, p, "/bin/sleep", {"5"}, options);
  CHECK(result.status == expected);
  CHECK(!result.child_pid && result.enforced_restrictions.empty() && result.inherited_ipc_fds.empty());
  CHECK(!isolation.has_kernel_attestation(d));
  CHECK(!isolation.stop(d));
  CHECK(fd_count() == count);
}
static void negative() {
  Supervisor supervisor;
  Isolation isolation(supervisor);
  auto d = domain(supervisor, supervisor.root());
  int pair[2]; CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
  Fd peer(pair[0]), source(pair[1]);
  Fd file(::open("/dev/null", O_RDONLY | O_CLOEXEC));
  Fd directory(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  Fd network(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  Fd unconnected(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  int datagrams[2]; CHECK(::socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, datagrams) == 0);
  Fd datagram_peer(datagrams[0]), datagram(datagrams[1]);
  auto strict = base_policy();
  auto p = strict; p.allow_ipc_fd(3); p.allow_ipc_fd(4);
  rejected(isolation, d, strict, {{{source.fd, 3}}});
  for (int fault : {1,2}) {
    spawn_fault=fault;
    rejected(isolation,d,p,{{{source.fd,3}}},S::setup_failed);
    CHECK(!spawn_fault);
  }
  memfd_fault=true;
  rejected(isolation,d,strict,{},S::setup_failed);
  CHECK(!memfd_fault && Isolation::last_kernel_setup_errno()==EMFILE);
  struct sigaction ignore{}, old{}; ignore.sa_handler=SIG_IGN; CHECK(::sigemptyset(&ignore.sa_mask)==0);
  CHECK(::sigaction(SIGCHLD,&ignore,&old)==0);
  auto denied=isolation.launch(d,strict,"/bin/true",{});
  CHECK(::sigaction(SIGCHLD,&old,nullptr)==0);
  CHECK(denied.status==S::denied && !denied.child_pid);
  { const auto count=fd_count();
    auto oversized=isolation.launch(d,strict,"/bin/true",{std::string(8*1024*1024,'x')});
    CHECK(oversized.status==S::denied && !oversized.child_pid && fd_count()==count); }
  rejected(isolation, d, p, {{{source.fd, 5}}});
  rejected(isolation, d, p, {{{source.fd, 2}}});
  rejected(isolation, d, p, {{{source.fd, 3}, {source.fd, 3}}});
  rejected(isolation, d, p, {{{-1, 3}}});
  rejected(isolation, d, p, {{{INT_MAX, 3}}});
  for (int fd : {file.fd, directory.fd, network.fd, unconnected.fd, datagram.fd})
    rejected(isolation, d, p, {{{source.fd, 3}, {fd, 4}}});
  Fd closed(::fcntl(source.fd, F_DUPFD_CLOEXEC, 200)); const int missing = closed.fd; closed.close();
  rejected(isolation, d, p, {{{source.fd, 3}, {missing, 4}}}, S::setup_failed);
  char tmp[] = "/tmp/workers-ipc-fifo-XXXXXX";
  Fd temp(::mkstemp(tmp)); CHECK(::unlink(tmp) == 0); CHECK(::mkfifo(tmp, 0600) == 0);
  Fd fifo(::open(tmp, O_RDWR | O_NONBLOCK | O_CLOEXEC)); CHECK(::unlink(tmp) == 0);
  rejected(isolation, d, p, {{{fifo.fd, 3}}});
  auto invalid = p; invalid.allowed_ipc_fds.insert(0);
  rejected(isolation, d, invalid, {});
  invalid = p; invalid.require(R::close_inherited_fds);
  rejected(isolation, d, invalid, {});
  invalid = strict; invalid.allowed_ipc_fds.insert(3);
  rejected(isolation, d, invalid, {});
  auto fail = p; fail.deny_syscall(SYS_fcntl, EIO);
  rejected(isolation, d, fail, {{{source.fd, 3}}}, S::setup_failed);
  CHECK(Isolation::last_kernel_setup_errno() == EIO);
  // Failed exec after successful descriptor preparation must not leak.
  const auto count = fd_count();
  auto result = isolation.launch(d, p, "/nonexistent-workers-u17a", {}, {{{source.fd, 3}}});
  CHECK(result.status == S::setup_failed && !result.child_pid && result.inherited_ipc_fds.empty());
  CHECK(fd_count() == count && !isolation.stop(d));
  CHECK(::fcntl(source.fd, F_GETFD) == FD_CLOEXEC);
  // A real short-lived image, with an injected failure of exit attestation.
  evidence_fault=true; evidence_injected=false;
  auto unverifiable=isolation.launch(d, strict, "/bin/true", {});
  CHECK(evidence_injected && !evidence_fault);
  CHECK(unverifiable.status==S::setup_failed && !unverifiable.child_pid);
  CHECK(!isolation.has_kernel_attestation(d) && !isolation.stop(d));
  CHECK(fd_count()==count);
  CHECK(isolation.set_policy(d, p));
  auto child = domain(supervisor, d);
  auto narrower = strict; narrower.allow_ipc_fd(3);
  CHECK(isolation.validate(d, child, narrower) == runtime::PolicyDecision::allowed);
  CHECK(isolation.validate(d, child, strict) == runtime::PolicyDecision::allowed);
  auto wider = p; wider.allow_ipc_fd(5);
  CHECK(isolation.validate(d, child, wider) == runtime::PolicyDecision::denied);
  rejected(isolation, child, wider, {{{source.fd, 5}}});
  CHECK(isolation.set_policy(child, strict));
  rejected(isolation, child, narrower, {{{source.fd, 3}}});
  // Legacy overload still attests strict closure, even under a scoped policy
  // with no actual mappings (use the scoped policy on its own domain).
  auto legacy = isolation.launch(d, p, "/bin/sleep", {"5"});
  CHECK(legacy.status == S::enforced && legacy.inherited_ipc_fds.empty());
  CHECK(legacy.enforced_restrictions.contains(R::close_inherited_fds));
  CHECK(isolation.stop(d));
  std::cout << "negative policy, type, ancestry, failure and ownership checks PASS\n";
}
static void positive(bool private_root, bool identity, bool cgroup = false) {
  Supervisor supervisor;
  Isolation isolation(supervisor);
  auto d = domain(supervisor, supervisor.root());
  int pair[2], pipe[2], extra_pipe[2];
  CHECK(::socketpair(AF_UNIX, (identity ? SOCK_SEQPACKET : SOCK_STREAM) | SOCK_CLOEXEC, 0, pair) == 0);
  CHECK(::pipe2(pipe, O_CLOEXEC) == 0);
  CHECK(::pipe2(extra_pipe, O_CLOEXEC) == 0);
  Fd peer(pair[0]), source(pair[1]), reader(pipe[0]), writer(pipe[1]);
  Fd extra_reader(extra_pipe[0]), extra_writer(extra_pipe[1]);
  Fd sentinel(::fcntl(source.fd, F_DUPFD, 100)); // intentionally NOT CLOEXEC
  // Force collision with the launcher's second socket FD in the absence of
  // snapshots at these slots. Snapshot allocation must be above all targets.
  Fd first(::fcntl(source.fd, F_DUPFD_CLOEXEC, 3));
  Fd second(::fcntl(source.fd, F_DUPFD_CLOEXEC, 3));
  const int extra = second.fd; first.close(); second.close();
  const int socket_target = identity ? source.fd : reader.fd;
  const int pipe_target = identity ? reader.fd : source.fd;
  auto p = base_policy();
  p.allow_ipc_fd(socket_target); p.allow_ipc_fd(pipe_target); p.allow_ipc_fd(extra);
  if (private_root) { p.enable_private_root(); p.deny_network_egress(); }
  if (cgroup) {
    if (const char* root = std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT"))
      CHECK(isolation.set_delegated_cgroup_root(root));
    p.restrict_memory_bytes(64ULL * 1024 * 1024);
    p.restrict_process_count(8);
  }
  const auto count = fd_count();
  if (cgroup) {
    const std::vector<std::string> args{std::to_string(socket_target),std::to_string(pipe_target),std::to_string(extra),"1"};
    arm_cgroup_allocation=true; cgroup_allocation_injected=false;
    auto failed=isolation.launch(d,p,IPC_PROBE_PATH,args,{{{source.fd,socket_target},{reader.fd,pipe_target},{extra_writer.fd,extra}}});
    CHECK(!arm_cgroup_allocation && !fail_cgroup_allocation && cgroup_allocation_injected);
    CHECK(failed.status==S::setup_failed && !failed.child_pid && !isolation.has_kernel_attestation(d));
    CHECK(!isolation.stop(d) && fd_count()==count);
  }
  auto result = isolation.launch(d, p, IPC_PROBE_PATH,
      {std::to_string(socket_target), std::to_string(pipe_target), std::to_string(extra), private_root ? "1" : "0"},
      {{{source.fd, socket_target}, {reader.fd, pipe_target}, {extra_writer.fd, extra}}});
  if (result.status != S::enforced)
    std::cerr << "launch status=" << static_cast<int>(result.status)
              << " kernel errno=" << Isolation::last_kernel_setup_errno() << '\n';
  CHECK(result.status == S::enforced && result.child_pid);
  CHECK(result.enforced_restrictions.contains(R::close_unlisted_fds));
  CHECK(!result.enforced_restrictions.contains(R::close_inherited_fds));
  CHECK(result.inherited_ipc_fds == std::vector<int>(p.allowed_ipc_fds.begin(), p.allowed_ipc_fds.end()));
  if (private_root) CHECK(result.enforced_restrictions.contains(R::network_namespace));
  std::filesystem::path cgroup_path;
  if (cgroup) {
    CHECK(result.enforced_restrictions.contains(R::cgroup_v2));
    std::ifstream membership("/proc/" + std::to_string(*result.child_pid) + "/cgroup");
    std::string line;
    while (std::getline(membership, line)) {
      if (line.starts_with("0::/")) cgroup_path = std::filesystem::path("/sys/fs/cgroup") /
          std::filesystem::path(line.substr(3)).relative_path();
    }
    CHECK(!cgroup_path.empty());
    std::ifstream memory(cgroup_path / "memory.max"), processes(cgroup_path / "pids.max");
    std::string limit;
    CHECK(std::getline(memory, limit) && limit == "67108864");
    CHECK(std::getline(processes, limit) && limit == "8");
    std::ifstream members(cgroup_path / "cgroup.procs");
    int pid, member_count = 0;
    while (members >> pid) ++member_count;
    CHECK(member_count >= 2); // wrapper and payload inherit the same leaf
  }
  CHECK(fd_count() == count + 1); // only managed pidfd remains in parent
  CHECK(::fcntl(source.fd, F_GETFD) == FD_CLOEXEC && ::fcntl(reader.fd, F_GETFD) == FD_CLOEXEC);
  CHECK(::fcntl(sentinel.fd, F_GETFD) == 0);
  source.close(); sentinel.close(); reader.close(); extra_writer.close();
  CHECK(::write(writer.fd, "P", 1) == 1); writer.close();
  CHECK(::send(peer.fd, "S", 1, MSG_NOSIGNAL) == 1);
  pollfd wait{peer.fd, POLLIN, 0}; CHECK(::poll(&wait, 1, 2000) == 1);
  char reply[2]{}; CHECK(::recv(peer.fd, reply, sizeof(reply), MSG_WAITALL) == 2);
  CHECK(std::string(reply, 2) == "OK");
  wait = {extra_reader.fd, POLLIN, 0}; CHECK(::poll(&wait, 1, 2000) == 1);
  char x{}; CHECK(::read(extra_reader.fd, &x, 1) == 1 && x == 'X');
  wait = {peer.fd, POLLIN, 0}; CHECK(::poll(&wait, 1, 2000) == 1);
  CHECK(::read(peer.fd, &x, 1) == 0); // wrapper must not retain mapped endpoint
  CHECK(isolation.has_kernel_attestation(d)); // EOF before process exits
  CHECK(isolation.stop(d));
  CHECK(!isolation.has_kernel_attestation(d));
  if (cgroup) CHECK(!std::filesystem::exists(cgroup_path));
  std::cout << (private_root ? "private root" : "seccomp") << " IPC mapping and EOF PASS\n";
}
// A host atfork callback must never run during isolated executable launch.
// This is a deterministic RED on the old direct-fork implementation.
static std::atomic<unsigned> host_forks{0};
static void atfork_prepare() { ++host_forks; }
struct ActiveHost {
  std::atomic<unsigned> progress{0};
  std::mutex mutex;
  std::vector<std::jthread> threads;
  PoolHandle pool = create_pool({.lanes = 2});
  ActiveHost() {
    CHECK(pool);
    CHECK(::pthread_atfork(atfork_prepare, nullptr, nullptr) == 0);
    for (int i = 0; i < 4; ++i) threads.emplace_back([this](std::stop_token stop) {
      while (!stop.stop_requested()) {
        std::lock_guard lock(mutex);
        std::string work(4096, 'x');
        if (work.size() == 4096) ++progress;
        std::this_thread::yield();
      }
    });
    while (progress.load() < 4) std::this_thread::yield();
  }
  ~ActiveHost() { threads.clear(); (void)pool.remove(); }
  void verify() const {
    CHECK(host_forks.load() == 0 && progress.load() >= 4);
    auto task = pool.push([] { return 42; });
    CHECK(task && task.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds(3)));
    CHECK(*task.take_result() == 42);
  }
};
static void concurrent() {
  Supervisor supervisor;
  Isolation isolation(supervisor);
  std::vector<runtime::DomainHandle> domains;
  for (int i = 0; i < 6; ++i) domains.push_back(domain(supervisor, supervisor.root()));
  const auto count = fd_count();
  std::atomic<unsigned> successes{0};
  std::vector<std::jthread> callers;
  for (auto d : domains) callers.emplace_back([&, d] {
    for (int i = 0; i < 3; ++i) {
      auto p = base_policy();
      auto result = isolation.launch(d, p, "/bin/sleep", {"5"});
      if (result.status != S::enforced || !result.child_pid || !isolation.has_kernel_attestation(d)) return;
      if (!isolation.stop(d) || isolation.has_kernel_attestation(d)) return;
      int status{};
      if (::waitpid(*result.child_pid, &status, WNOHANG) != -1 || errno != ECHILD) return;
      ++successes;
    }
  });
  callers.clear();
  CHECK(successes == 18 && fd_count() == count);
  std::cout << "18 concurrent launch/stop/reap transactions PASS\n";
}
static void setup_timeout() {
  Supervisor supervisor;
  Isolation isolation(supervisor);
  auto d = domain(supervisor, supervisor.root());
  const auto count = fd_count();
  isolation.fail_next_setup_after(26);
  const auto start = std::chrono::steady_clock::now();
  auto result = isolation.launch(d, base_policy(), "/bin/sleep", {"5"});
  const auto elapsed = std::chrono::steady_clock::now() - start;
  CHECK(result.status == S::setup_failed && !result.child_pid && result.enforced_restrictions.empty());
  CHECK(Isolation::last_kernel_setup_errno() == ETIMEDOUT);
  CHECK(elapsed >= std::chrono::seconds(4) && elapsed < std::chrono::seconds(9));
  CHECK(!isolation.stop(d) && !isolation.has_kernel_attestation(d) && fd_count() == count);
  int status{}; CHECK(::waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
  auto healthy = isolation.launch(d, base_policy(), "/bin/sleep", {"5"});
  CHECK(healthy.status == S::enforced && isolation.stop(d));
  std::cout << "setup timeout, reap, FD cleanup and retry PASS\n";
}
int main(int argc, char** argv) try {
  CHECK(argc == 2);
  const std::string mode = argv[1];
  ActiveHost host;
  if (mode == "negative") negative();
  else if (mode == "basic") { positive(false, false); positive(false, true); }
  else if (mode == "private") positive(true, false);
  else if (mode == "private-cgroup") positive(true, false, true);
  else if (mode == "concurrent") concurrent();
  else if (mode == "timeout") setup_timeout();
  else if (mode == "missing-helper") {
    Supervisor supervisor;
    Isolation isolation(supervisor);
    auto d = domain(supervisor, supervisor.root());
    rejected(isolation, d, base_policy(), {}, S::setup_failed);
    CHECK(Isolation::last_kernel_setup_errno() == ENOENT);
    std::cout << "missing installed helper fails closed; no fork fallback\n";
  }
  else CHECK(false);
  host.verify();
  return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
