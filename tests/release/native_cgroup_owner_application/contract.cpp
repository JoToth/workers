// Installed application integration contract. Fixed, inert owner operation.
// No cgroup changes, policy requests, or actual workload launch in this test.
#include <Workers/runtime/native_cgroup_owner_server.hpp>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
using namespace Workers::runtime;
using namespace std::chrono_literals;
namespace {
struct Fd { int n=-1; ~Fd(){ if(n>=0) ::close(n); } void close(){ if(n>=0) ::close(n); n=-1; } };
void check(bool v,const char* msg){ if(!v) throw std::runtime_error(msg); }
struct Child { pid_t pid=-1; ~Child(){ if(pid>0){ ::kill(pid,SIGKILL); int s; while(::waitpid(pid,&s,0)<0 && errno==EINTR){} } } };
struct Inert final : OwnerLaunchOperation {
  OwnerLaunchResult result; int calls=0;
  explicit Inert(OwnerLaunchResult r):result(r){}
  OwnerLaunchResult execute(std::chrono::steady_clock::time_point) noexcept override { ++calls; return result; }
};
std::string read_all(int fd){ std::string s; char b[1024]; for(;;){ auto n=::read(fd,b,sizeof b); if(n<0 && errno==EINTR) continue; check(n>=0,"read output"); if(!n) return s; s.append(b,static_cast<std::size_t>(n)); check(s.size()<8192,"oversized output"); } }
struct Observation { OwnerLaunchResult result; int calls; int exit; std::string out,err; };
Observation run(const char* executable,bool reference,OwnerLaunchResult result){
  int sv[2], gate[2], output[2], errors[2];
  check(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,sv)==0,"socketpair"); Fd owner{sv[0]}, endpoint{sv[1]};
  check(::pipe2(gate,O_CLOEXEC)==0,"gate"); Fd gr{gate[0]},gw{gate[1]};
  check(::pipe2(output,O_CLOEXEC)==0,"stdout pipe"); Fd outr{output[0]},outw{output[1]};
  check(::pipe2(errors,O_CLOEXEC)==0,"stderr pipe"); Fd errr{errors[0]},errw{errors[1]};
  const auto fd=std::to_string(endpoint.n), pid=std::to_string(::getpid()), uid=std::to_string(::geteuid()), gid=std::to_string(::getegid());
  Child child{::fork()}; check(child.pid>=0,"fork");
  if(child.pid==0){
    owner.close(); gw.close(); outr.close(); errr.close();
    if(::dup2(outw.n,STDOUT_FILENO)<0 || ::dup2(errw.n,STDERR_FILENO)<0 || ::fcntl(endpoint.n,F_SETFD,0)<0) _exit(125);
    outw.close(); errw.close(); char ch; ssize_t n; do{n=::read(gr.n,&ch,1);}while(n<0 && errno==EINTR);
    if(n!=1 || ch!='G') _exit(125);
    gr.close();
    if(reference) ::execl(executable,executable,fd.c_str(),pid.c_str(),uid.c_str(),gid.c_str(),static_cast<char*>(nullptr));
    else ::execl(executable,executable,"--owner-launch",fd.c_str(),pid.c_str(),uid.c_str(),gid.c_str(),static_cast<char*>(nullptr));
    _exit(126);
  }
  endpoint.close(); gr.close(); outw.close(); errw.close();
  Inert operation(result);
  NativeCgroupOwnerServer server(owner.n,{child.pid,::geteuid(),::getegid()},operation,2s);
  check(::write(gw.n,"G",1)==1,"release gate"); gw.close();
  const auto served=server.serve_once(); owner.close();
  int status=0; const auto deadline=std::chrono::steady_clock::now()+3s;
  for(;;){const auto w=::waitpid(child.pid,&status,WNOHANG); if(w==child.pid){child.pid=-1;break;} if(w<0 && errno==EINTR) continue; check(w==0 && std::chrono::steady_clock::now()<deadline,"child wait");std::this_thread::sleep_for(5ms);}
  check(WIFEXITED(status),"child terminated abnormally");
  return {served,operation.calls,WEXITSTATUS(status),read_all(outr.n),read_all(errr.n)};
}
void describe(const char* label,const Observation& o){ std::cout<<label<<": calls="<<o.calls<<" server_status="<<static_cast<int>(o.result.status)<<" server_errno="<<o.result.error<<" exit="<<o.exit<<" stdout=["<<o.out<<"] stderr=["<<o.err<<"]\n"; }
}
int main(int argc,char** argv){
  try{
    check(argc==3,"reference client and installed secure_sandbox required");
    ::signal(SIGPIPE,SIG_IGN);
    const auto yes=OwnerLaunchResult{OwnerLaunchStatus::completed,0};
    const auto no=OwnerLaunchResult{OwnerLaunchStatus::denied,EACCES};
    const auto ref=run(argv[1],true,yes); describe("reference",ref);
    check(ref.calls==1 && ref.result.status==yes.status && ref.result.error==0 && ref.exit==0 && ref.out=="OWNER-LAUNCH-COMPLETED\n" && ref.err.empty(),"reference control failed");
    const auto ref_no=run(argv[1],true,no); describe("reference denial",ref_no);
    check(ref_no.calls==1 && ref_no.result.status==no.status && ref_no.result.error==EACCES && ref_no.exit==1 && ref_no.out.empty(),"reference denial failed");
    std::cout<<"CONTROL PASS: installed reference owner client completion and refusal\n";
    const auto app=run(argv[2],false,yes); describe("application",app);
    const auto app_no=run(argv[2],false,no); describe("application denial",app_no);
    const std::string old_usage="Usage: secure_sandbox <child-executable> [--fds | --network | --limits | --fail-closed]\n";
    auto missing=[&](const Observation& o){return o.calls==0 && o.exit==2 && o.out.empty() && o.err==old_usage && o.result.status==OwnerLaunchStatus::denied && o.result.error==EPROTO;};
    if(missing(app) && missing(app_no)) { std::cout<<"EXPECTED-RED: installed application lacks explicit owner mode; no operation executed\n";return 8; }
    check(app.calls==1 && app.result.status==yes.status && app.result.error==0 && app.exit==0 && app.out=="owner_launch=completed\n" && app.err.empty(),"application completion contract");
    check(app_no.calls==1 && app_no.result.status==no.status && app_no.result.error==EACCES && app_no.exit==1 && app_no.out.empty() && app_no.err=="Secure Sandbox: owner launch status=denied errno=13\n","application denial contract");
    std::cout<<"PASS: installed application explicit owner completion and refusal (2/2; no cgroup evidence)\n";return 0;
  }catch(const std::exception& e){ std::cerr<<"BLOCKED/UNEXPECTED: "<<e.what()<<'\n';return 9; }
}
