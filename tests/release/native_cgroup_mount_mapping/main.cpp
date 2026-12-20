// Installed production consumer. Only test infrastructure changes the mount
// namespace; the production API alone performs cgroup bootstrap/cleanup.
#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include <Workers/runtime/linux_isolation.hpp>
#include <cerrno>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <linux/capability.h>
#include <linux/magic.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using Workers::runtime::NativeCgroupBootstrap;
namespace {
const fs::path conventional = "/sys/fs/cgroup";
constexpr int red = 8, unexpected = 9;
void require(bool ok, const std::string& msg) { if (!ok) throw std::runtime_error(msg); }
void syscall_ok(int result, const char* msg) { if (result != 0) throw std::runtime_error(std::string(msg)+": errno="+std::to_string(errno)); }
std::string read(const fs::path& p) {
  std::ifstream in(p); require(bool(in), "read: "+p.string());
  std::string s((std::istreambuf_iterator<char>(in)), {}); require(!in.bad(), "read: "+p.string()); return s;
}
void write(const fs::path& p, const std::string& value) {
  std::ofstream out(p); require(bool(out), "open write: "+p.string()); out << value; out.close(); require(bool(out), "write: "+p.string());
}
std::string membership() {
  std::istringstream in(read("/proc/self/cgroup")); std::string line;
  while (std::getline(in,line)) if (line.starts_with("0::/")) return line.substr(3);
  throw std::runtime_error("unified membership missing");
}
std::string hierarchy(const fs::path& p) {
  const auto s=p.string(), base=conventional.string();
  require(s.starts_with(base+"/"), "fixture not below conventional mount"); return s.substr(base.size());
}
bool token(const std::string& s, const std::string& wanted) {
  std::istringstream in(s); std::string word; while (in>>word) if (word==wanted) return true; return false;
}
bool blank(const std::string& s) { return s.find_first_not_of(" \t\r\n")==s.npos; }
bool no_children(const fs::path& p) { for(const auto& e:fs::directory_iterator(p)) if(e.is_directory()) return false; return true; }
struct stat info(const fs::path& p) { struct stat s{}; syscall_ok(::stat(p.c_str(),&s), "stat fixture"); return s; }
bool same(const struct stat& a,const struct stat& b) { return a.st_dev==b.st_dev && a.st_ino==b.st_ino; }
bool mount_record(const std::string& root,const fs::path& target,const std::string& type) {
  std::istringstream in(read("/proc/self/mountinfo")); std::string line;
  while(std::getline(in,line)) {
    std::istringstream fields(line); std::string id,parent,dev,r,t,opts,f;
    if(!(fields>>id>>parent>>dev>>r>>t>>opts)) continue;
    while(fields>>f && f!="-") {}
    if(fields>>f && r==root && t==target.string() && f==type) return true;
  } return false;
}
void private_namespace() {
  const auto uid=::geteuid(), gid=::getegid();
  require(uid!=0 && gid!=0, "normal non-root uid/gid required");
  const auto before=fs::read_symlink("/proc/self/ns/mnt");
  // Retain the original nonzero numeric uid/gid. A mapping to namespace root
  // would invalidate the production non-root contract. No host capabilities.
  syscall_ok(::unshare(CLONE_NEWUSER), "unshare user namespace");
  write("/proc/self/setgroups","deny\n");
  write("/proc/self/uid_map",std::to_string(uid)+" "+std::to_string(uid)+" 1\n");
  write("/proc/self/gid_map",std::to_string(gid)+" "+std::to_string(gid)+" 1\n");
  require(::geteuid()==uid && ::getegid()==gid, "uid/gid mapping mismatch");
  syscall_ok(::unshare(CLONE_NEWNS), "unshare mount namespace");
  require(fs::read_symlink("/proc/self/ns/mnt")!=before,"mount namespace unchanged");
  syscall_ok(::mount(nullptr,"/",nullptr,MS_REC|MS_PRIVATE,nullptr),"private propagation");
}
void bind(const fs::path& source,const fs::path& target) { syscall_ok(::mount(source.c_str(),target.c_str(),nullptr,MS_BIND,nullptr),"bind cgroup mount"); }
void mask_conventional() { syscall_ok(::mount("tmpfs",conventional.c_str(),"tmpfs",MS_NOSUID|MS_NODEV|MS_NOEXEC,"size=64k,mode=0555"),"mask conventional mount"); }
void drop_caps() {
  syscall_ok(::prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0),"no_new_privs");
  __user_cap_header_struct h{_LINUX_CAPABILITY_VERSION_3,0}; __user_cap_data_struct d[2]{};
  syscall_ok(static_cast<int>(::syscall(SYS_capset,&h,d)),"capset zero");
  syscall_ok(static_cast<int>(::syscall(SYS_capget,&h,d)),"capget");
  require(!d[0].effective && !d[1].effective && !d[0].permitted && !d[1].permitted && !d[0].inheritable && !d[1].inheritable,"capabilities remain");
}
void check_cgroup(const fs::path& p) { struct statfs s{}; syscall_ok(::statfs(p.c_str(),&s),"statfs"); require(s.f_type==CGROUP2_SUPER_MAGIC,"not cgroup2"); }
bool clean(const fs::path& p,const std::string& member) {
  return membership()==member && read(p/"cgroup.procs")==std::to_string(::getpid())+"\n" && blank(read(p/"cgroup.subtree_control")) && no_children(p);
}
// Independent kernel authorization control, using only the exclusive fixture.
// This is test setup, not a production alternative bootstrap implementation.
void kernel_roundtrip(const fs::path& mapped,const std::string& member) {
  const auto control=mapped/"test-mapping-control";
  require(fs::create_directory(control),"mapped kernel mkdir control");
  const auto pid=std::to_string(::getpid())+"\n";
  try {
    write(control/"cgroup.procs",pid);
    require(membership()==member+"/test-mapping-control" && blank(read(mapped/"cgroup.procs")) && read(control/"cgroup.procs")==pid,"mapped kernel migration control");
    write(mapped/"cgroup.subtree_control","+memory +pids\n");
    const auto enabled=read(mapped/"cgroup.subtree_control");
    require(token(enabled,"memory") && token(enabled,"pids"),"mapped kernel activation control");
    write(mapped/"cgroup.subtree_control","-memory -pids\n");
    write(mapped/"cgroup.procs",pid);
    require(fs::remove(control) && clean(mapped,member),"mapped kernel restoration control");
  } catch(...) {
    // Best effort only on the test-owned fixture; the parent verifies removal.
    try { write(mapped/"cgroup.subtree_control","-memory -pids\n"); } catch(...) {}
    try { write(mapped/"cgroup.procs",pid); } catch(...) {}
    std::error_code ec; fs::remove(control,ec); throw;
  }
}
bool isolation_visible() { Workers::runtime::Supervisor s; Workers::runtime::LinuxIsolation i(s); return i.kernel_interface_visible(Workers::runtime::IsolationRequirement::cgroup_v2); }
bool isolation_accepts(const fs::path& p) { Workers::runtime::Supervisor s; Workers::runtime::LinuxIsolation i(s); return i.set_delegated_cgroup_root(p.string()); }
int fixture(const fs::path& base,const fs::path& owned,const fs::path& alias,const fs::path& sibling,std::string_view mode) {
  const auto member=hierarchy(owned); const auto inode=info(owned);
  check_cgroup(owned); require(inode.st_uid==::geteuid() && clean(owned,member),"raw singleton ownership");
  const auto controllers=read(owned/"cgroup.controllers");
  require(read(owned/"cgroup.type")=="domain\n" && token(controllers,"memory") && token(controllers,"pids") && !::access(owned.c_str(),W_OK) && !::access((owned/"cgroup.procs").c_str(),W_OK) && !::access((owned/"cgroup.subtree_control").c_str(),W_OK),"raw delegation access");
  fs::path mapped=owned; fs::path foreign;
  if(mode=="rooted") {
    private_namespace(); bind(owned,conventional); mapped=conventional;
    require(mount_record(member,conventional,"cgroup2"),"rooted bind mountinfo mismatch"); drop_caps();
  } else if(mode=="alternate") {
    private_namespace(); bind(base,alias); mask_conventional(); mapped=alias/owned.filename(); foreign=alias/sibling.filename();
    require(mount_record(hierarchy(base),alias,"cgroup2") && mount_record("/",conventional,"tmpfs"),"alternate mountinfo mismatch"); drop_caps();
  }
  check_cgroup(mapped); require(same(inode,info(mapped)) && clean(mapped,member) && info(mapped).st_uid==::geteuid(),"effective inode/membership mismatch");
  require(!::access(mapped.c_str(),W_OK) && !::access((mapped/"cgroup.procs").c_str(),W_OK) && !::access((mapped/"cgroup.subtree_control").c_str(),W_OK),"mapped delegation not writable");
  kernel_roundtrip(mapped,member);
  std::string foreign_before; if(!foreign.empty()) { check_cgroup(foreign); foreign_before=read(foreign/"cgroup.procs"); require(!foreign_before.empty() && !isolation_accepts(foreign),"foreign sibling accepted"); }
  std::cout<<"CONTROL PASS "<<mode<<": same_inode=1 singleton=1 writable=1 kernel_roundtrip=1 mountinfo=1\n";
  const bool visible=isolation_visible();
  const bool legacy=isolation_accepts(mapped);
  NativeCgroupBootstrap b; const int e=b.acquire();
  if(mode!="conventional" && visible==(mode=="rooted") && !legacy && e==ENOTSUP && !b.cleanup_errno() && b.root().empty() && clean(mapped,member) && (foreign.empty() || read(foreign/"cgroup.procs")==foreign_before)) {
    std::cout<<"FAIL "<<mode<<": valid mount mapping rejected; native=ENOTSUP isolation=denied visible="<<visible<<" unchanged=1\n"; return red;
  }
  require(visible && legacy && e==0,"mapping result native="+std::to_string(e)+" isolation="+std::to_string(legacy));
  const auto leaf="workers-native-runner-"+std::to_string(::getpid()); const auto runner=mapped/leaf;
  const auto enabled=read(mapped/"cgroup.subtree_control");
  require(b.root()==mapped && membership()==member+"/"+leaf && blank(read(mapped/"cgroup.procs")) && read(runner/"cgroup.procs")==std::to_string(::getpid())+"\n" && token(enabled,"memory") && token(enabled,"pids"),"active mapped lifecycle");
  require(isolation_accepts(mapped),"mapped manager root rejected after bootstrap");
  require(b.close()==0 && !b.cleanup_errno() && b.root().empty() && clean(mapped,member) && (foreign.empty() || read(foreign/"cgroup.procs")==foreign_before),"mapped cleanup or foreign membership");
  std::cout<<"PASS "<<mode<<": visible=1 isolation=1 bootstrap=1 restored=1\n"; return 0;
}
int suite(const fs::path& alias) {
  const char* env=std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT"); require(env && ::geteuid()!=0,"normal-user delegated test scope required");
  const auto base=fs::canonical(env), sibling=fs::path(conventional.string()+membership());
  require(sibling.parent_path()==base && mount_record("/",conventional,"cgroup2"),"conventional fixture parent required");
  const auto original_mount_ns=fs::read_symlink("/proc/self/ns/mnt");
  const auto original_mount=info(conventional);
  const auto original_alias=info(alias);
  int result=0;
  for(const std::string mode:{"conventional","rooted","alternate"}) {
    const auto owned=base/("workers-05b2-"+mode+"-"+std::to_string(::getpid())); require(fs::create_directory(owned),"fixture create");
    std::cout.flush(); std::cerr.flush(); const auto pid=::fork();
    if(pid==0) { int rc=unexpected; try {write(owned/"cgroup.procs",std::to_string(::getpid())+"\n"); rc=fixture(base,owned,alias,sibling,mode);} catch(const std::exception& e){std::cerr<<"FAIL unexpected "<<mode<<": "<<e.what()<<'\n';} std::cout.flush(); std::cerr.flush(); _exit(rc); }
    int status{}; pid_t w=-1; if(pid>0) do{w=::waitpid(pid,&status,0);}while(w<0 && errno==EINTR);
    bool removed=false;
    for(int attempt=0;attempt<100;++attempt) { std::error_code ec; if(fs::remove(owned,ec)){removed=true;break;} std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    require(removed,"fixture cleanup"); require(pid>0 && w==pid && WIFEXITED(status),"fixture wait");
    require(fs::read_symlink("/proc/self/ns/mnt")==original_mount_ns && same(original_mount,info(conventional)) && same(original_alias,info(alias)) && fs::is_empty(alias),"parent mount namespace changed");
    const int rc=WEXITSTATUS(status); if(rc==unexpected || (rc!=0 && rc!=red)) result=unexpected; else if(rc==red && result==0) result=red;
  }
  std::cout<<"PASS parent mount namespace and fixture cleanup\n";
  return result;
}
int readonly(const fs::path& alias) {
  struct statfs s{}; syscall_ok(::statfs(conventional.c_str(),&s),"statfs read-only"); require(s.f_flags & ST_RDONLY,"read-only cgroup required");
  const auto member=membership(); const auto inode=info(conventional);
  private_namespace(); bind(conventional,alias); mask_conventional(); require(mount_record("/",alias,"cgroup2") && mount_record("/",conventional,"tmpfs"),"readonly mount records"); drop_caps();
  check_cgroup(alias); require(same(inode,info(alias)),"readonly inode");
  NativeCgroupBootstrap b; const int e=b.acquire(); require(e!=0 && !b.cleanup_errno() && b.root().empty() && membership()==member,"readonly refused without mutation");
  std::cout<<"PASS readonly-mount-control: real_bind=1 private_namespace=1 caps=0 denied=1 unchanged=1 errno="<<e<<'\n';
  if(!isolation_visible()) { std::cout<<"FAIL readonly visibility: real cgroup2 mount hidden from interface discovery\n"; return red; }
  std::cout<<"PASS readonly visibility: real cgroup2 mount discovered\n"; return 0;
}
}
int main(int argc,char** argv) {
  try { require(argc==3,"usage: contract host|--local-readonly ALIAS"); const fs::path alias=argv[2]; require(fs::is_directory(alias) && fs::is_empty(alias),"empty alias mountpoint required");
    if(std::string_view(argv[1])=="host") return suite(alias);
    if(std::string_view(argv[1])=="--local-readonly") return readonly(alias);
    throw std::runtime_error("unknown mode");
  } catch(const std::exception& e){std::cerr<<"FAIL unexpected: "<<e.what()<<'\n';return unexpected;}
}
