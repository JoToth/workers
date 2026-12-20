// Installed Release consumer. All production operations run on a real, fresh,
// exclusively owned delegation. Only selected syscall failures are injected.
#include "faults.hpp"
#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using Workers::runtime::NativeCgroupBootstrap;
using faults::Point;
namespace {
constexpr int unexpected = 9;
int fail(const std::string& msg) { std::cerr << "FAIL unexpected: " << msg << std::endl; return unexpected; }
std::string read(const fs::path& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("read failed: " + path.string());
  std::string result((std::istreambuf_iterator<char>(in)), {});
  if (in.bad()) throw std::runtime_error("read failed: " + path.string());
  return result;
}
std::string member() {
  std::ifstream in("/proc/self/cgroup"); std::string line;
  while (std::getline(in, line)) if (line.starts_with("0::/")) return "/sys/fs/cgroup" + line.substr(3);
  throw std::runtime_error("unified membership missing");
}
std::string pid_line() { return std::to_string(::getpid()) + "\n"; }
fs::path runner_for(const fs::path& root, pid_t pid) {
  return root / ("workers-native-runner-" + std::to_string(pid));
}
bool blank(const std::string& s) { return s.find_first_not_of(" \t\r\n") == std::string::npos; }
bool token(const std::string& s, const std::string& wanted) {
  std::istringstream input(s); std::string word;
  while (input >> word) if (word == wanted) return true;
  return false;
}
bool only_child(const fs::path& root, const fs::path& child = {}) {
  unsigned n = 0;
  for (const auto& entry : fs::directory_iterator(root)) {
    if (!entry.is_directory()) continue;
    if (child.empty() || entry.path() != child || ++n != 1) return false;
  }
  return n == (child.empty() ? 0u : 1u);
}
bool owned_cgroup(const fs::path& path) {
  struct stat st{}; struct statfs fs{};
  return ::lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() &&
      ::statfs(path.c_str(), &fs) == 0 && fs.f_type == CGROUP2_SUPER_MAGIC;
}
int pinned(const fs::path& path) {
  int count = 0;
  for (const auto& fd : fs::directory_iterator("/proc/self/fd")) {
    std::error_code ec;
    if (fs::read_symlink(fd.path(), ec) == path && !ec) ++count;
  }
  return count;
}
bool clean(const fs::path& root) {
  return member() == root && read(root/"cgroup.procs") == pid_line() &&
      blank(read(root/"cgroup.subtree_control")) && only_child(root);
}
bool state(const fs::path& root, const fs::path& runner, bool moved, bool enabled) {
  const auto control = read(root/"cgroup.subtree_control");
  std::istringstream words(control); std::string a,b,c;
  const bool correct_control = enabled ? ((words >> a >> b) && !(words >> c) &&
      ((a=="memory" && b=="pids") || (a=="pids" && b=="memory"))) : blank(control);
  return correct_control && owned_cgroup(runner) && only_child(root, runner) && only_child(runner) &&
      member() == (moved ? runner : root) &&
      (moved ? blank(read(root/"cgroup.procs")) && read(runner/"cgroup.procs") == pid_line()
             : read(root/"cgroup.procs") == pid_line() && blank(read(runner/"cgroup.procs")));
}
bool released(const fs::path& root, const fs::path& runner, const NativeCgroupBootstrap& b) {
  return b.root().empty() && b.cleanup_errno() == 0 && clean(root) && pinned(root)==0 && pinned(runner)==0;
}
bool retry(const fs::path& root, const fs::path& runner, NativeCgroupBootstrap& b) {
  if (!released(root,runner,b) || b.close() || b.acquire() || b.root()!=root ||
      !state(root,runner,true,true) || b.close() || !released(root,runner,b)) return false;
  NativeCgroupBootstrap other;
  return other.acquire()==0 && other.root()==root && other.close()==0 && released(root,runner,other);
}
bool reserved(const NativeCgroupBootstrap& owner) {
  NativeCgroupBootstrap other;
  return owner.root().empty() && other.acquire()==EBUSY && other.cleanup_errno()==0 &&
      other.root().empty() && other.close()==0;
}
int baseline(const fs::path& root, const fs::path& runner) {
  NativeCgroupBootstrap b;
  if (!retry(root,runner,b)) return fail("baseline acquire/close/reacquire");
  std::cout << "PASS baseline: restored=1 reacquired=1" << std::endl; return 0;
}
int acquire_failure(const fs::path& root, const fs::path& runner, std::string_view mode, Point point) {
  NativeCgroupBootstrap b;
  faults::arm(root,runner,point,EIO);
  const int result=b.acquire(); const int rollback=b.cleanup_errno(); const auto hits=faults::disarm();
  if (hits.first!=1 || hits.second!=0 || hits.enabled_by_kernel!=(point==Point::enable_readback) ||
      result!=EIO || rollback || !retry(root,runner,b))
    return fail(std::string(mode)+" errno="+std::to_string(result)+" cleanup="+std::to_string(rollback)+" hits="+std::to_string(hits.first));
  std::cout << "PASS " << mode << ": injected=1 original_errno=EIO restored=1 reacquired=1" << std::endl;
  return 0;
}
int close_failure(const fs::path& root, const fs::path& runner, std::string_view mode, Point point) {
  NativeCgroupBootstrap b;
  if (b.acquire() || b.root()!=root || !state(root,runner,true,true)) return fail("close precondition");
  faults::arm(root,runner,point,EIO);
  const int result=b.close(); const auto hits=faults::disarm();
  if (hits.first!=1 || hits.second!=0 || result!=EIO || b.cleanup_errno()!=EIO ||
      !state(root,runner,point!=Point::remove,point==Point::disable) || !reserved(b) ||
      pinned(root)!=1 || pinned(runner)!=1 || b.close() || !retry(root,runner,b))
    return fail(std::string(mode)+" errno="+std::to_string(result)+" hits="+std::to_string(hits.first));
  std::cout << "PASS " << mode << ": injected=1 cleanup_errno=EIO reserved=1 restored=1 reacquired=1" << std::endl;
  return 0;
}
int dual_failure(const fs::path& root, const fs::path& runner) {
  NativeCgroupBootstrap b;
  faults::arm(root,runner,Point::enable_readback,EIO,Point::disable,EACCES);
  const int result=b.acquire(), rollback=b.cleanup_errno(); const auto hits=faults::disarm();
  if (hits.first!=1 || hits.second!=1 || !hits.enabled_by_kernel || result!=EIO || rollback!=EACCES ||
      !state(root,runner,true,true) || !reserved(b) || pinned(root)!=1 || pinned(runner)!=1 ||
      b.close() || !retry(root,runner,b))
    return fail("dual failure errno="+std::to_string(result)+" cleanup="+std::to_string(rollback)+" hits="+std::to_string(hits.first)+"/"+std::to_string(hits.second));
  std::cout << "PASS dual-failure: injected=2 original_errno=EIO cleanup_errno=EACCES reserved=1 restored=1 reacquired=1" << std::endl;
  return 0;
}
int pin_failure(const fs::path& root, const fs::path& runner) {
  NativeCgroupBootstrap b;
  faults::arm(root,runner,Point::pin_runner,EMFILE);
  const int result=b.acquire(), rollback=b.cleanup_errno(); const auto hits=faults::disarm();
  if (hits.first!=1 || hits.second!=0 || hits.enabled_by_kernel || result!=EMFILE || !b.root().empty())
    return fail("pin fault not observed: errno="+std::to_string(result)+" hits="+std::to_string(hits.first));
  const int close_result=b.close();
  if (rollback==ESTALE && close_result==ESTALE && b.cleanup_errno()==ESTALE &&
      state(root,runner,false,false) && pinned(root)==1 && pinned(runner)==0 && reserved(b)) {
    // Exact existing fail-closed but unrecoverable state. Do not repair it in
    // the consumer. Parent will reclaim its own empty disposable fixture only
    // after this process exits and no production reservation remains live.
    std::cout << "FAIL pin-runner: injected=1 original_errno=EMFILE cleanup_errno=ESTALE retry=ESTALE reserved=1 empty_runner=1 membership_unchanged=1" << std::endl;
    return 8;
  }
  if (close_result || !retry(root,runner,b)) return fail("pin rollback retry failed outside expected baseline");
  std::cout << "PASS pin-runner: injected=1 original_errno=EMFILE restored=1 reacquired=1" << std::endl;
  return 0;
}
// Two separately observed pin failures leave an outstanding reservation;
// only a later explicit close may finish recovery. The replacement variant
// is a negative identity test confined to the child's disposable fixture.
int pin_retry(const fs::path& root, const fs::path& runner, bool replaced) {
  NativeCgroupBootstrap b;
  faults::arm(root,runner,Point::pin_runner,EMFILE,Point::pin_runner,EMFILE);
  const int result=b.acquire(), rollback=b.cleanup_errno(); const auto hits=faults::disarm();
  if (result!=EMFILE || rollback!=EMFILE || hits.first!=1 || hits.second!=1 ||
      hits.enabled_by_kernel || !state(root,runner,false,false) || !reserved(b) ||
      pinned(root)!=1 || pinned(runner)!=0)
    return fail("pin retry precondition errno="+std::to_string(result)+" cleanup="+std::to_string(rollback));
  if (!replaced) {
    if (b.close() || !retry(root,runner,b)) return fail("persistent pin error recovery");
    std::cout << "PASS pin-retry: injected=2 original_errno=EMFILE cleanup_errno=EMFILE reserved=1 restored=1 reacquired=1" << std::endl;
    return 0;
  }
  // Hold a separate descriptor to the original until the replacement exists,
  // so its inode cannot be silently reused in this controlled negative test.
  const int original=::open(runner.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
  struct stat before{}, after{}, final{};
  if (original<0 || ::fstat(original,&before) || !fs::remove(runner) ||
      ::mkdir(runner.c_str(),0700) || ::lstat(runner.c_str(),&after) ||
      (before.st_dev==after.st_dev && before.st_ino==after.st_ino)) {
    if (original>=0) ::close(original);
    return fail("replacement fixture identity");
  }
  const bool denied=b.close()==ESTALE && b.cleanup_errno()==ESTALE &&
      b.close()==ESTALE && b.cleanup_errno()==ESTALE && reserved(b) &&
      state(root,runner,false,false) && ::lstat(runner.c_str(),&final)==0 &&
      final.st_dev==after.st_dev && final.st_ino==after.st_ino && pinned(root)==1 && pinned(runner)==0;
  ::close(original);
  if (!denied) return fail("replacement identity not preserved");
  std::cout << "PASS pin-identity-change: injected=2 denied=ESTALE reserved=1 replacement_unchanged=1" << std::endl;
  // Object destruction must also refuse replacement. Parent removes its own
  // disposable fixture only after the child exits, never as library recovery.
  return 0;
}
int fixture(const fs::path& root, std::string_view mode) {
  if (::geteuid()==0 || !owned_cgroup(root) || !clean(root) || read(root/"cgroup.type")!="domain\n" ||
      ::access(root.c_str(),W_OK) || ::access((root/"cgroup.procs").c_str(),W_OK) ||
      ::access((root/"cgroup.subtree_control").c_str(),W_OK) ||
      !token(read(root/"cgroup.controllers"),"memory") || !token(read(root/"cgroup.controllers"),"pids"))
    return fail("fixture control");
  const auto runner=runner_for(root,::getpid());
  std::cout << "CONTROL PASS " << mode << ": singleton=1 owned_writable=1 domain=1 controllers=present" << std::endl;
  if (mode=="baseline") return baseline(root,runner);
  if (mode=="migrate-write") return acquire_failure(root,runner,mode,Point::migrate);
  if (mode=="enable-write") return acquire_failure(root,runner,mode,Point::enable);
  if (mode=="enable-readback") return acquire_failure(root,runner,mode,Point::enable_readback);
  if (mode=="close-disable") return close_failure(root,runner,mode,Point::disable);
  if (mode=="close-restore") return close_failure(root,runner,mode,Point::restore);
  if (mode=="close-remove") return close_failure(root,runner,mode,Point::remove);
  if (mode=="dual-failure") return dual_failure(root,runner);
  if (mode=="pin-runner") return pin_failure(root,runner);
  if (mode=="pin-retry") return pin_retry(root,runner,false);
  if (mode=="pin-identity-change") return pin_retry(root,runner,true);
  return fail("unknown fixture mode");
}
bool remove_empty(const fs::path& root) {
  if (!owned_cgroup(root) || !only_child(root) || !blank(read(root/"cgroup.procs")) ||
      !blank(read(root/"cgroup.subtree_control"))) return false;
  // Bounded retry only for delayed kernel removal of an already reaped process.
  for (int i=0;i<100;++i) {
    std::error_code ec;
    if (fs::remove(root,ec)) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return false;
}
int run_fixture(const fs::path& base, std::string_view mode) {
  const auto root=base/("workers-05b3-"+std::string(mode)+"-"+std::to_string(::getpid()));
  if (!fs::create_directory(root)) return fail("fixture mkdir");
  struct stat identity{};
  if (::lstat(root.c_str(),&identity)) return fail("fixture identity");
  const std::string mode_arg(mode);
  const pid_t pid=::fork();
  if (pid==0) {
    std::ofstream out(root/"cgroup.procs"); out<<::getpid()<<'\n'; out.close();
    if (!out) _exit(125);
    ::execl("/proc/self/exe","native_cgroup_rollback_contract","--fixture",root.c_str(),mode_arg.c_str(),static_cast<char*>(nullptr));
    _exit(125);
  }
  int status{}; pid_t w=-1;
  if (pid>0) do {w=::waitpid(pid,&status,0);} while(w<0 && errno==EINTR);
  if (pid<=0 || w!=pid || !WIFEXITED(status)) return fail("fixture process");
  const int result=WEXITSTATUS(status);
  struct stat current{};
  if (::lstat(root.c_str(),&current) || identity.st_dev!=current.st_dev || identity.st_ino!=current.st_ino)
    return fail("fixture identity changed");
  if (result==8 && mode=="pin-runner") {
    const auto runner=runner_for(root,pid);
    if (!blank(read(root/"cgroup.procs")) || !blank(read(root/"cgroup.subtree_control")) ||
        !only_child(root,runner) || !remove_empty(runner)) return fail("disposable RED fixture cleanup");
    std::cout << "PASS RED fixture-only reclamation after process exit" << std::endl;
  }
  if (result==0 && mode=="pin-identity-change") {
    const auto replacement=runner_for(root,pid);
    if (!blank(read(root/"cgroup.procs")) || !blank(read(root/"cgroup.subtree_control")) ||
        !only_child(root,replacement) || !remove_empty(replacement)) return fail("replacement fixture cleanup");
    std::cout << "PASS replacement fixture preserved through destructor and reclaimed after process exit" << std::endl;
  }
  if (!remove_empty(root)) return fail("fixture cleanup");
  return result==0 || (result==8 && mode=="pin-runner") ? result : fail("fixture exit="+std::to_string(result));
}
int suite() {
  const char* configured=std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");
  if (!configured || ::geteuid()==0) return fail("delegated normal-user environment required");
  const auto root=fs::canonical(configured); const fs::path runner=member();
  const auto controls=read(root/"cgroup.subtree_control");
  struct stat initial{}, final{};
  if (runner.parent_path()!=root || !owned_cgroup(root) || !owned_cgroup(runner) ||
      !only_child(root,runner) || !clean(runner) || !blank(read(root/"cgroup.procs")) ||
      !token(controls,"memory") || !token(controls,"pids") || ::lstat(root.c_str(),&initial))
    return fail("parent delegation control");
  int result=0;
  for (auto mode:{"baseline","migrate-write","enable-write","enable-readback","close-disable","close-restore","close-remove","dual-failure","pin-runner","pin-retry","pin-identity-change"}) {
    const int e=run_fixture(root,mode);
    if (e==unexpected) return e;
    if (e==8) result=8;
  }
  if (::lstat(root.c_str(),&final) || final.st_dev!=initial.st_dev || final.st_ino!=initial.st_ino ||
      !only_child(root,runner) || !clean(runner) || !blank(read(root/"cgroup.procs")) ||
      read(root/"cgroup.subtree_control")!=controls) return fail("parent state changed");
  std::cout << "PASS parent delegation and fixture cleanup" << std::endl;
  return result;
}
// Check the injector independently on a private temporary directory. This is
// NOT a cgroup test: it establishes exact failure routing and pass-through.
int injector_test(const fs::path& root) {
  struct stat st{};
  if (::lstat(root.c_str(),&st) || !S_ISDIR(st.st_mode) || st.st_uid!=::geteuid() ||
      (st.st_mode & 0777)!=0700 || !fs::is_empty(root)) return fail("private empty injector directory required");
  const auto runner=runner_for(root,::getpid());
  if (!fs::create_directory(runner)) return fail("injector runner mkdir");
  for (auto path:{root/"cgroup.procs",root/"cgroup.subtree_control",runner/"cgroup.procs"}) {
    std::ofstream out(path); if (!out) return fail("injector file");
  }
  const int dir=::open(root.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
  if (dir<0) return fail("injector root open");
  faults::arm(root,runner,Point::pin_runner,EMFILE);
  int x=::openat(dir,runner.filename().c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
  const int e=errno;
  int y=::openat(dir,runner.filename().c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
  auto hits=faults::disarm();
  if (x>=0 || e!=EMFILE || y<0 || hits.first!=1 || hits.second) return fail("injector pin one-shot");
  ::close(y);
  faults::arm(root,runner,Point::pin_runner,EMFILE,Point::pin_runner,ENFILE);
  x=::openat(dir,runner.filename().c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC); const int first_error=errno;
  y=::openat(dir,runner.filename().c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC); const int second_error=errno;
  const int z=::openat(dir,runner.filename().c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
  hits=faults::disarm();
  if (z>=0) ::close(z);
  if (x>=0 || first_error!=EMFILE || y>=0 || second_error!=ENFILE || z<0 || hits.first!=1 || hits.second!=1)
    return fail("injector pin two-shot");
  std::cout << "PASS injector two-shot pin and passthrough (not kernel evidence)" << std::endl;
  const int c=::openat(dir,"cgroup.subtree_control",O_WRONLY|O_CLOEXEC);
  if (c<0) return fail("injector control open");
  faults::arm(root,runner,Point::enable_readback,EIO,Point::disable,EACCES);
  const auto enabled=::write(c,"+memory +pids",13);
  x=::openat(dir,"cgroup.subtree_control",O_RDONLY|O_CLOEXEC); const int read_error=errno;
  const auto disabled=::write(c,"-memory -pids",13); const int disable_error=errno;
  hits=faults::disarm();
  if (enabled!=13 || x>=0 || read_error!=EIO || disabled>=0 || disable_error!=EACCES ||
      hits.first!=1 || hits.second!=1 || !hits.enabled_by_kernel) return fail("injector dual one-shot");
  faults::arm(root,runner,Point::enable,EIO);
  const auto rejected=::write(c,"+memory +pids",13); const int enable_error=errno;
  const auto accepted=::write(c,"+memory +pids",13); hits=faults::disarm();
  ::close(c);
  if (rejected>=0 || enable_error!=EIO || accepted!=13 || hits.first!=1 || !hits.enabled_by_kernel)
    return fail("injector enable one-shot");
  for (auto point:{Point::migrate,Point::restore}) {
    const bool move=point==Point::migrate;
    const int fd=::open(((move?runner:root)/"cgroup.procs").c_str(),O_WRONLY|O_CLOEXEC);
    if (fd<0) return fail("injector procs open");
    const auto pid=std::to_string(::getpid());
    faults::arm(root,runner,point,EIO);
    const auto unmatched=::write(fd,"x",1);
    const auto denied=::write(fd,pid.data(),pid.size()); const int error=errno;
    const auto passed=::write(fd,pid.data(),pid.size()); hits=faults::disarm();
    ::close(fd);
    if (unmatched!=1 || denied>=0 || error!=EIO || passed!=static_cast<ssize_t>(pid.size()) || hits.first!=1)
      return fail("injector migration one-shot");
  }
  fs::remove(runner/"cgroup.procs");
  faults::arm(root,runner,Point::remove,EIO);
  x=::unlinkat(dir,runner.filename().c_str(),AT_REMOVEDIR); const int remove_error=errno;
  y=::unlinkat(dir,runner.filename().c_str(),AT_REMOVEDIR); hits=faults::disarm();
  ::close(dir);
  if (x>=0 || remove_error!=EIO || y || hits.first!=1 || hits.second) return fail("injector remove one-shot");
  std::cout << "PASS injector self-test: pin=1 dual=2 enable=1 migrate=1 restore=1 remove=1 passthrough=1 (not kernel evidence)" << std::endl;
  return 0;
}
}
int main(int argc, char** argv) {
  try {
    if (argc==4 && std::string_view(argv[1])=="--fixture") return fixture(argv[2],argv[3]);
    if (argc==3 && std::string_view(argv[1])=="--injector-self-test") return injector_test(argv[2]);
    if (argc==2 && std::string_view(argv[1])=="--local-readonly") {
      struct statvfs st{};
      if (::statvfs("/sys/fs/cgroup",&st) || !(st.f_flag & ST_RDONLY)) return fail("readonly mount required");
      const auto before=member(); NativeCgroupBootstrap b;
      const int e=b.acquire();
      if (!e || b.cleanup_errno() || !b.root().empty() || b.close() || member()!=before) return fail("readonly refusal");
      std::cout << "PASS readonly refusal: errno="<<e<<" unchanged=1" << std::endl; return 0;
    }
    if (argc==1) return suite();
    return fail("invalid invocation");
  } catch(const std::exception& e) { faults::disarm(); return fail(e.what()); }
}
