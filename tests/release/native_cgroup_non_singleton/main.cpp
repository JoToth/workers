// Installed acceptance contract: only disposable, authorized test fixtures.
#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using Workers::runtime::NativeCgroupBootstrap;
namespace {
constexpr int unexpected = 9;
int fail(std::string_view message) { std::cerr << "FAIL: " << message << '\n'; return unexpected; }
std::string read(const fs::path& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("open: " + path.string());
  std::string result((std::istreambuf_iterator<char>(in)), {});
  if (in.bad()) throw std::runtime_error("read: " + path.string());
  return result;
}
fs::path membership(pid_t pid) {
  std::istringstream in(read(fs::path("/proc") / std::to_string(pid) / "cgroup"));
  std::string line;
  while (std::getline(in, line)) if (line.starts_with("0::/")) return "/sys/fs/cgroup" + line.substr(3);
  throw std::runtime_error("missing unified membership");
}
std::vector<pid_t> members(const fs::path& root) {
  std::istringstream in(read(root / "cgroup.procs"));
  std::vector<pid_t> pids;
  for (pid_t p; in >> p;) pids.push_back(p);
  if (!in.eof()) throw std::runtime_error("invalid cgroup.procs");
  std::sort(pids.begin(), pids.end());
  return pids;
}
bool token(const std::string& value, std::string_view name) {
  std::istringstream in(value); std::string word;
  while (in >> word) if (word == name) return true;
  return false;
}
bool blank(const std::string& value) { return value.find_first_not_of(" \t\r\n") == std::string::npos; }
std::vector<std::string> children(const fs::path& root) {
  std::vector<std::string> result;
  for (const auto& entry : fs::directory_iterator(root)) if (entry.is_directory()) result.push_back(entry.path().filename().string());
  std::sort(result.begin(), result.end());
  return result;
}
struct Snapshot {
  std::vector<pid_t> pids;
  std::string available, enabled, type;
  std::vector<std::string> subgroups;
  bool operator==(const Snapshot&) const = default;
};
Snapshot snapshot(const fs::path& root) {
  return {members(root), read(root / "cgroup.controllers"), read(root / "cgroup.subtree_control"), read(root / "cgroup.type"), children(root)};
}
bool owned_writable(const fs::path& root) {
  struct stat st{}; struct statfs s{};
  return ::geteuid()!=0 && !::stat(root.c_str(), &st) && st.st_uid==::geteuid() &&
      !::statfs(root.c_str(), &s) && s.f_type==CGROUP2_SUPER_MAGIC && !(s.f_flags & ST_RDONLY) &&
      !::access(root.c_str(), W_OK) && !::access((root/"cgroup.procs").c_str(), W_OK) &&
      !::access((root/"cgroup.subtree_control").c_str(), W_OK);
}
bool wait_ok(pid_t pid) noexcept {
  int status{}; pid_t r;
  do { r=::waitpid(pid, &status, 0); } while (r<0 && errno==EINTR);
  return r==pid && WIFEXITED(status) && WEXITSTATUS(status)==0;
}
// EOF releases only the child created by this test, even on exceptions.
struct Child {
  pid_t pid=-1;
  int release=-1;
  Child()=default;
  Child(const Child&)=delete;
  Child& operator=(const Child&)=delete;
  bool finish() noexcept {
    if (release>=0) { ::close(release); release=-1; }
    if (pid<=0) return false;
    const bool ok=wait_ok(pid); pid=-1; return ok;
  }
  ~Child() { (void)finish(); }
};
int fixture(const fs::path& root) {
  const auto self=::getpid();
  const auto initial=snapshot(root);
  if (!owned_writable(root) || membership(self)!=root || initial.pids!=std::vector<pid_t>{self} ||
      initial.type!="domain\n" || !blank(initial.enabled) || !initial.subgroups.empty() ||
      !token(initial.available,"memory") || !token(initial.available,"pids")) return fail("singleton preflight");
  NativeCgroupBootstrap b;
  Child child;
  int release[2], ready[2];
  if (::pipe(release)) return fail("release pipe");
  if (::pipe(ready)) { ::close(release[0]); ::close(release[1]); return fail("ready pipe"); }
  child.pid=::fork();
  if (child.pid==0) {
    ::close(release[1]); ::close(ready[0]);
    const char marker='Y';
    if (::write(ready[1], &marker, 1)!=1) _exit(125);
    ::close(ready[1]); char value{}; ssize_t n;
    do { n=::read(release[0], &value, 1); } while(n<0 && errno==EINTR);
    ::close(release[0]); _exit(n==0?0:125);
  }
  ::close(release[0]); ::close(ready[1]); child.release=release[1];
  char marker{}; ssize_t n;
  do { n=::read(ready[0], &marker, 1); } while(n<0 && errno==EINTR);
  ::close(ready[0]);
  if (child.pid<=0 || n!=1 || marker!='Y') return fail("child readiness");
  auto expected=std::vector<pid_t>{self,child.pid}; std::sort(expected.begin(),expected.end());
  auto before=initial; before.pids=expected;
  if (snapshot(root)!=before || membership(self)!=root || membership(child.pid)!=root) return fail("two live process preflight");
  std::cout << "CONTROL PASS non-singleton: live_processes=2 owned_writable=1 domain=1 controllers=present no_children=1\n" << std::flush;
  const int e=b.acquire(); const int rollback=b.cleanup_errno(); const bool unpublished=b.root().empty();
  const bool unchanged=snapshot(root)==before && membership(self)==root && membership(child.pid)==root;
  const int closed=b.close();
  if(e!=EBUSY || rollback || !unpublished || !unchanged || closed || b.cleanup_errno() || snapshot(root)!=before ||
     membership(self)!=root || membership(child.pid)!=root) {
    std::cerr << "FAIL non-singleton: acquire=" << e << " cleanup=" << rollback << " unpublished=" << unpublished << " unchanged=" << unchanged << " close=" << closed << '\n';
    return unexpected;
  }
  std::cout << "PASS non-singleton: denied=EBUSY cleanup_errno=0 memberships_unchanged=1 controllers_unchanged=1 no_children=1 root_unpublished=1\n";
  if (!child.finish() || snapshot(root)!=initial || membership(self)!=root) return fail("reap and singleton restoration");
  std::cout << "CONTROL PASS singleton: child_reaped=1 live_processes=1 original_state=1\n";
  if (b.acquire()) return fail("singleton acquisition after refusal");
  const auto runner=membership(self);
  const auto active=snapshot(root);
  if (b.root()!=root.string() || runner.parent_path()!=root || !active.pids.empty() ||
      active.subgroups!=std::vector<std::string>{runner.filename().string()} ||
      !token(active.enabled,"memory") || !token(active.enabled,"pids") || members(runner)!=initial.pids) return fail("singleton active state");
  if (b.close() || b.cleanup_errno() || !b.root().empty() || snapshot(root)!=initial || membership(self)!=root) return fail("singleton cleanup");
  std::cout << "PASS singleton: acquired_after_refusal=1 controllers_enabled=1 restored=1 runner_removed=1\n";
  return 0;
}
int suite() {
  const char* configured=std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");
  if (!configured || ::geteuid()==0) return fail("normal-user delegated test scope required");
  const auto base=fs::canonical(configured), parent=membership(::getpid());
  if (parent.parent_path()!=base || !owned_writable(base)) return fail("test adapter placement");
  const auto base_before=snapshot(base), parent_before=snapshot(parent);
  if (!base_before.pids.empty() || parent_before.pids!=std::vector<pid_t>{::getpid()} ||
      !token(base_before.enabled,"memory") || !token(base_before.enabled,"pids")) return fail("test adapter control");
  const auto root=base/("workers-05b4-"+std::to_string(::getpid()));
  if (!fs::create_directory(root)) return fail("fixture creation");
  const auto pid=::fork();
  if (pid==0) {
    std::ofstream out(root/"cgroup.procs"); out<<::getpid()<<'\n'; out.close();
    if (!out) _exit(125);
    ::execl("/proc/self/exe","native_cgroup_non_singleton_contract","--fixture",root.c_str(),static_cast<char*>(nullptr));
    _exit(125);
  }
  const bool passed=pid>0 && wait_ok(pid);
  bool removed=false;
  for (int i=0;i<100;++i) {
    std::error_code ec;
    if(fs::remove(root,ec)) { removed=true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  if (!removed || snapshot(base)!=base_before || snapshot(parent)!=parent_before || membership(::getpid())!=parent) return fail("parent fixture cleanup");
  std::cout << "PASS parent delegation and fixture cleanup\n";
  return passed?0:fail("fixture failed");
}
}
int main(int argc,char** argv) {
  try {
    if(argc==3 && std::string_view(argv[1])=="--fixture") return fixture(argv[2]);
    if(argc==2 && std::string_view(argv[1])=="--readonly") {
      struct statfs s{};
      if (::statfs("/sys/fs/cgroup",&s) || !(s.f_flags & ST_RDONLY)) return fail("read-only mount required");
      const auto before=read("/proc/self/cgroup"); NativeCgroupBootstrap b;
      const int e=b.acquire();
      if(!e || b.cleanup_errno() || !b.root().empty() || b.close() || read("/proc/self/cgroup")!=before) return fail("readonly refusal");
      std::cout << "PASS readonly-control: denied=1 unchanged=1 errno=" << e << '\n'; return 0;
    }
    if(argc==1) return suite();
    return fail("invalid invocation");
  } catch(const std::exception& e) { return fail(e.what()); }
}
