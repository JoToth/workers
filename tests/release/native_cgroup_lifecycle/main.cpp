// 05b1 installed consumer contract. Test infrastructure owns the fixtures;
// only the production API performs bootstrap/controller activation.
#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include <Workers/runtime/linux_isolation.hpp>
#include <barrier>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <sstream>
#include <chrono>
#include <stdexcept>
#include <sys/statvfs.h>
#include <thread>
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using Workers::runtime::NativeCgroupBootstrap;
namespace {
constexpr int unexpected = 9;
int fail(std::string_view msg) { std::cerr << "FAIL unexpected: " << msg << '\n'; return unexpected; }
std::string member() {
  std::ifstream in("/proc/self/cgroup"); std::string line;
  while (std::getline(in, line)) if (line.starts_with("0::/")) return "/sys/fs/cgroup" + line.substr(3);
  return {};
}
std::string read(const fs::path& path) {
  std::ifstream in(path); if (!in) throw std::runtime_error("read failed: " + path.string());
  std::string result((std::istreambuf_iterator<char>(in)), {});
  if (in.bad()) throw std::runtime_error("read failed: " + path.string());
  return result;
}
bool blank(const std::string& value) { return value.find_first_not_of(" \t\r\n") == std::string::npos; }
bool token(const std::string& value, const std::string& name) {
  std::istringstream in(value); std::string word;
  while (in >> word) if (word == name) return true;
  return false;
}
bool no_children(const fs::path& path) {
  for (const auto& entry : fs::directory_iterator(path)) if (entry.is_directory()) return false;
  return true;
}
bool clean(const fs::path& root) {
  return member() == root && read(root / "cgroup.procs") == std::to_string(::getpid()) + "\n" &&
      blank(read(root / "cgroup.subtree_control")) && no_children(root);
}
bool active(const fs::path& root, const fs::path& runner, const NativeCgroupBootstrap& b) {
  const auto controls = read(root / "cgroup.subtree_control");
  return b.root() == root && runner.parent_path() == root && member() == runner &&
      blank(read(root / "cgroup.procs")) && token(controls, "memory") && token(controls, "pids");
}
int pinned(const fs::path& path) {
  int count = 0;
  for (const auto& fd : fs::directory_iterator("/proc/self/fd")) {
    std::error_code ec;
    if (fs::read_symlink(fd.path(), ec) == path && !ec) ++count;
  }
  return count;
}
bool wait_ok(pid_t pid, int expected = 0) {
  int status{}; pid_t r;
  do { r = ::waitpid(pid, &status, 0); } while (r < 0 && errno == EINTR);
  return r == pid && WIFEXITED(status) && WEXITSTATUS(status) == expected;
}
int basic(const fs::path& root, bool dotted) {
  NativeCgroupBootstrap b;
  const int e = b.acquire();
  if (dotted && e == EPERM && b.cleanup_errno() == 0 && b.root().empty() && clean(root)) {
    std::cout << "FAIL dotted-name: valid owned cgroup rejected with EPERM; unchanged=1\n";
    return 8;
  }
  if (e) return fail("bootstrap errno=" + std::to_string(e));
  const fs::path runner = member();
  if (!active(root, runner, b)) return fail("basic lifecycle");
  if (dotted) {
    // The production LinuxIsolation parser must accept the same delegation,
    // not merely NativeCgroupBootstrap. Check real membership in the runner.
    Workers::runtime::Supervisor supervisor;
    Workers::runtime::LinuxIsolation isolation(supervisor);
    if (!isolation.set_delegated_cgroup_root(b.root())) return fail("dotted isolation root validation");
    std::cout << "PASS dotted isolation root validation\n";
  }
  if (b.close() || !clean(root)) return fail("basic lifecycle");
  std::cout << "PASS " << (dotted ? "dotted-name" : "plain-name") << ": bootstrap=1 restored=1\n";
  return 0;
}
int concurrent(const fs::path& root) {
  NativeCgroupBootstrap a,b; int x=-1,y=-1;
  std::barrier start(3);
  std::thread first([&]{start.arrive_and_wait(); x=a.acquire();});
  std::thread second([&]{start.arrive_and_wait(); y=b.acquire();});
  start.arrive_and_wait(); first.join(); second.join();
  if (!((x==0 && y==EBUSY) || (y==0 && x==EBUSY))) return fail("concurrent outcomes " + std::to_string(x) + "/" + std::to_string(y));
  auto& winner = x==0 ? a : b; auto& loser = x==0 ? b : a;
  if (!active(root, member(), winner) || !loser.root().empty() || loser.cleanup_errno() || loser.close() || winner.close() || !clean(root)) return fail("concurrent ownership/restoration");
  if (loser.acquire() || !active(root, member(), loser) || loser.close() || !clean(root)) return fail("concurrent reacquire");
  std::cout << "PASS concurrent-ownership: winners=1 busy=1 reacquired=1 restored=1\n";
  return 0;
}
int exec_child(const fs::path& root, const fs::path& runner, int ready, int release) {
  if (member() != runner || pinned(root) != 0 || pinned(runner) != 0) return fail("exec membership or inherited cgroup descriptors");
  char value='Y'; if (::write(ready,&value,1)!=1) return fail("exec ready write");
  ::close(ready);
  ssize_t n; do { n=::read(release,&value,1); } while (n<0 && errno==EINTR);
  ::close(release); return n==0 ? 0 : fail("exec release pipe");
}
int exec_lifecycle(const fs::path& root) {
  NativeCgroupBootstrap b;
  if (b.acquire()) return fail("exec acquire");
  const fs::path runner = member();
  if (!active(root, runner, b) || pinned(root)!=1 || pinned(runner)!=1) return fail("parent pinned FDs");
  int ready[2], release[2];
  if (::pipe(ready)) return fail("ready pipe");
  if (::pipe(release)) { ::close(ready[0]); ::close(ready[1]); return fail("release pipe"); }
  const auto ready_arg=std::to_string(ready[1]), release_arg=std::to_string(release[0]);
  const pid_t pid=::fork();
  if (pid==0) {
    ::close(ready[0]); ::close(release[1]);
    ::execl("/proc/self/exe","native_cgroup_lifecycle_contract","--exec-check",root.c_str(),runner.c_str(),ready_arg.c_str(),release_arg.c_str(),static_cast<char*>(nullptr));
    _exit(125);
  }
  ::close(ready[1]); ::close(release[0]);
  if (pid<0) { ::close(ready[0]); ::close(release[1]); return fail("fork"); }
  char value{}; ssize_t n; do { n=::read(ready[0],&value,1); } while (n<0 && errno==EINTR);
  ::close(ready[0]);
  bool refused=false;
  if (n==1 && value=='Y') {
    refused=b.close()==EBUSY && b.cleanup_errno()==EBUSY && b.root().empty() && member()==runner &&
       token(read(root/"cgroup.subtree_control"),"memory") && token(read(root/"cgroup.subtree_control"),"pids") && fs::is_directory(runner);
  }
  ::close(release[1]);
  const bool reaped=wait_ok(pid);
  if (!refused || !reaped || b.close() || !clean(root) || pinned(root)!=0 || pinned(runner)!=0) return fail("exec cleanup conflict/retry");
  std::cout << "PASS exec-lifecycle: inherited_fds=0 live_child_denied=1 reaped=1 restored=1\n";
  return 0;
}
int denied(const fs::path& root, bool missing) {
  NativeCgroupBootstrap b;
  if (missing) {
    if (b.acquire()!=ENODEV || b.cleanup_errno() || !b.root().empty() || !clean(root)) return fail("missing controller refusal");
    std::cout << "PASS missing-controllers: denied=1 unchanged=1\n"; return 0;
  }
  struct stat st{}; if (::stat(root.c_str(),&st) || ::chmod(root.c_str(),st.st_mode & 0555)) return fail("permission fixture chmod");
  // Only the test-owned directory is made non-writable. The actual kernel
  // must reject mkdir; open/read of controller files is still allowed.
  const int e=b.acquire(); const int rollback=b.cleanup_errno();
  if (::chmod(root.c_str(),st.st_mode & 0777)) return fail("permission restoration");
  if (e!=EACCES || rollback || !b.root().empty() || !clean(root)) return fail("mkdir permission refusal errno="+std::to_string(e));
  if (b.acquire() || !active(root,member(),b) || b.close() || !clean(root)) return fail("permission retry");
  std::cout << "PASS permission-retry: denied=1 unchanged=1 reacquired=1 restored=1\n"; return 0;
}
int fixture(const fs::path& root, std::string_view mode) {
  struct stat st{}; struct statfs fs{};
  if (::geteuid()==0 || ::stat(root.c_str(),&st) || st.st_uid!=::geteuid() || ::statfs(root.c_str(),&fs) || fs.f_type!=CGROUP2_SUPER_MAGIC ||
      !clean(root) || read(root/"cgroup.type")!="domain\n" || ::access(root.c_str(),W_OK) ||
      ::access((root/"cgroup.procs").c_str(),W_OK) || ::access((root/"cgroup.subtree_control").c_str(),W_OK)) return fail("raw scope control");
  const auto available=read(root/"cgroup.controllers");
  const bool both=token(available,"memory") && token(available,"pids");
  if (both==(mode=="missing-controllers")) return fail("fixture controller availability");
  std::cout << "CONTROL PASS " << mode << ": singleton=1 owned_writable=1 domain=1 controllers=" << (both?"present":"missing") << '\n';
  if (mode=="plain-name" || mode=="dotted-name") return basic(root,mode=="dotted-name");
  if (mode=="concurrent-ownership") return concurrent(root);
  if (mode=="exec-lifecycle") return exec_lifecycle(root);
  if (mode=="missing-controllers" || mode=="permission-retry") return denied(root,mode=="missing-controllers");
  return fail("unknown fixture mode");
}
int run_fixture(const fs::path& base, std::string_view mode) {
  const fs::path root=base/(std::string("workers-05b1-")+(mode=="dotted-name"?"valid..name":std::string(mode))+"-"+std::to_string(::getpid()));
  if (!fs::create_directory(root)) return fail("fixture mkdir");
  const std::string mode_arg(mode);
  const pid_t pid=::fork();
  if (pid==0) {
    std::ofstream out(root/"cgroup.procs"); out<<::getpid()<<'\n'; out.close();
    if (!out) _exit(125);
    ::execl("/proc/self/exe","native_cgroup_lifecycle_contract","--fixture",root.c_str(),mode_arg.c_str(),static_cast<char*>(nullptr)); _exit(125);
  }
  int status{}; pid_t w=-1;
  if (pid>0) do {w=::waitpid(pid,&status,0);} while(w<0 && errno==EINTR);
  bool removed=false;
  for(int i=0;i<100;++i) {std::error_code ec; if(fs::remove(root,ec)){removed=true;break;} std::this_thread::sleep_for(std::chrono::milliseconds(2));}
  if (!removed || w!=pid || pid<=0 || !WIFEXITED(status)) return fail("fixture process or cleanup");
  const int e=WEXITSTATUS(status);
  if (e==0 || (e==8 && mode=="dotted-name")) return e;
  return fail("fixture failure exit="+std::to_string(e));
}
int suite() {
  const char* configured=std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");
  if (!configured || ::geteuid()==0) return fail("delegated normal-user environment required");
  Workers::runtime::Supervisor s; Workers::runtime::LinuxIsolation isolation(s);
  if (!isolation.set_delegated_cgroup_root(configured)) return fail("explicit delegated control");
  const auto root=fs::canonical(configured); const fs::path runner=member();
  if (runner.parent_path()!=root || !blank(read(runner/"cgroup.subtree_control"))) return fail("test runner placement");
  int result=0;
  for (auto mode:{"plain-name","concurrent-ownership","exec-lifecycle","missing-controllers","permission-retry","dotted-name"}) {
    const int e=run_fixture(std::string_view(mode)=="missing-controllers"?runner:root,mode);
    if(e==unexpected) result=unexpected; else if(e==8 && result==0) result=8;
  }
  return result;
}
}
int main(int argc,char** argv) {
  try {
    if (argc==4 && std::string_view(argv[1])=="--fixture") return fixture(argv[2],argv[3]);
    if (argc==6 && std::string_view(argv[1])=="--exec-check") return exec_child(argv[2],argv[3],std::stoi(argv[4]),std::stoi(argv[5]));
    if (argc==2 && std::string_view(argv[1])=="--unauthorized") {
      struct statfs st{};
      if (::statfs("/sys/fs/cgroup",&st) || !(st.f_flags & ST_RDONLY)) return fail("read-only test mount required");
      const auto before=member(); NativeCgroupBootstrap b; const int e=b.acquire();
      if (!e || b.cleanup_errno() || !b.root().empty() || member()!=before) return fail("read-only refusal");
      std::cout << "PASS readonly-control: denied=1 unchanged=1 errno=" << e << '\n'; return 0;
    }
    if (argc==1) return suite();
    return fail("invalid invocation");
  } catch(const std::exception& e){return fail(e.what());}
}
