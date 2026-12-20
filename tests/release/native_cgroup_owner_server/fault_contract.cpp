// Test-only, negative syscall observations on a local socket pair. The
// interposers are not installed and are never linked into Workers.
#include <Workers/runtime/native_cgroup_owner_server.hpp>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <dlfcn.h>
#include <iostream>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>
namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;
using S=OwnerLaunchStatus;
enum class Point { none, setup, poll_invalid, poll_hangup, poll_error, poll_retry,
                   recv_retry, recv_error, control, send_retry, send_error, send_short };
thread_local Point point=Point::none;
thread_local unsigned hits=0;
struct Arm { explicit Arm(Point p){if(point!=Point::none)std::abort();point=p;hits=0;}~Arm(){point=Point::none;}};
bool hit(Point p){if(point!=p||hits)return false;++hits;return true;}
template<class T>T next(const char* name){auto p=reinterpret_cast<T>(dlsym(RTLD_NEXT,name));if(!p)std::abort();return p;}
int fail(int e){errno=e;return -1;}
void check(bool v,const char* why){if(!v)throw std::runtime_error(why);}
struct Pair {int fd[2];Pair(){check(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,fd)==0,"socketpair");}~Pair(){close(fd[0]);close(fd[1]);}};
struct Operation final:OwnerLaunchOperation{int calls=0;OwnerLaunchResult execute(std::chrono::steady_clock::time_point) noexcept override{++calls;return {S::completed,0};}};
OwnerSocketPeer self(){return {getpid(),geteuid(),getegid()};}
bool eq(OwnerLaunchResult r,S s,int e){return r.status==s&&r.error==e;}
constexpr std::array<unsigned char,5> request{'W','O','L','1',1};
constexpr std::array<unsigned char,9> reply{'W','O','L','1',0,0,0,0,0};
void serve_fault(Point fault,S status,int error,int calls){
  Pair p;Operation op;NativeCgroupOwnerServer s(p.fd[1],self(),op,2s);
  check(send(p.fd[0],request.data(),request.size(),MSG_NOSIGNAL)==5,"send request");
  OwnerLaunchResult r{};{Arm a(fault);r=s.serve_once();check(hits==1,"fault did not route");}
  check(eq(r,status,error)&&op.calls==calls,"fault classification");
  check(eq(s.serve_once(),S::denied,EALREADY)&&op.calls==calls,"repeat execution");
  pollfd pf{p.fd[0],POLLIN,0};
  if(status==S::completed){std::array<unsigned char,9> actual{};check(poll(&pf,1,1000)==1&&recv(p.fd[0],actual.data(),actual.size(),0)==9&&actual==reply,"success reply");}
  else check(poll(&pf,1,0)==0,"unexpected reply");
}
}
extern "C" int setsockopt(int fd,int level,int name,const void* value,socklen_t len) noexcept {
  using Fn=int(*)(int,int,int,const void*,socklen_t);
  if(level==SOL_SOCKET&&name==SO_PASSCRED&&hit(Point::setup))return fail(EIO);
  static const auto real=next<Fn>("setsockopt");return real(fd,level,name,value,len);
}
extern "C" int poll(pollfd* fds,nfds_t n,int timeout){
  using Fn=int(*)(pollfd*,nfds_t,int);
  if(n==1&&timeout>0){
    if(hit(Point::poll_invalid)){fds[0].revents=POLLNVAL;return 1;}
    if(hit(Point::poll_hangup)){fds[0].revents=POLLHUP;return 1;}
    if(hit(Point::poll_error))return fail(EIO);
    if(hit(Point::poll_retry))return fail(EINTR);
  }
  static const auto real=next<Fn>("poll");return real(fds,n,timeout);
}
extern "C" ssize_t recvmsg(int fd,msghdr* msg,int flags){
  using Fn=ssize_t(*)(int,msghdr*,int);
  const bool target=flags==(MSG_DONTWAIT|MSG_TRUNC|MSG_CMSG_CLOEXEC);
  if(target&&hit(Point::recv_retry))return fail(EAGAIN);
  if(target&&hit(Point::recv_error))return fail(EIO);
  static const auto real=next<Fn>("recvmsg");auto result=real(fd,msg,flags);
  if(target&&result>=0&&hit(Point::control)){
    auto* c=CMSG_FIRSTHDR(msg);if(!c||c->cmsg_level!=SOL_SOCKET||c->cmsg_type!=SCM_CREDENTIALS)std::abort();
    c->cmsg_type=-1; // negative-only test; never changes credentials to valid ones
  }
  return result;
}
extern "C" ssize_t send(int fd,const void* data,size_t n,int flags){
  using Fn=ssize_t(*)(int,const void*,size_t,int);
  if(n==9&&flags==(MSG_DONTWAIT|MSG_NOSIGNAL)){
    if(hit(Point::send_retry))return fail(EINTR);
    if(hit(Point::send_error))return fail(EIO);
    if(hit(Point::send_short))return 1; // no bytes sent
  }
  static const auto real=next<Fn>("send");return real(fd,data,n,flags);
}
int main()try{
  {Pair p;Operation op;Arm a(Point::setup);NativeCgroupOwnerServer s(p.fd[1],self(),op,1s);check(hits==1&&eq(s.serve_once(),S::denied,EIO)&&op.calls==0,"setup fault");}
  serve_fault(Point::poll_invalid,S::failed,EBADF,0);
  serve_fault(Point::poll_hangup,S::failed,EPIPE,0);
  serve_fault(Point::poll_error,S::failed,EIO,0);
  serve_fault(Point::poll_retry,S::completed,0,1);
  serve_fault(Point::recv_retry,S::completed,0,1);
  serve_fault(Point::recv_error,S::failed,EIO,0);
  serve_fault(Point::control,S::denied,EPROTO,0);
  serve_fault(Point::send_retry,S::completed,0,1);
  serve_fault(Point::send_error,S::indeterminate,EIO,1);
  serve_fault(Point::send_short,S::indeterminate,EPROTO,1);
  std::cout<<"PASS: owner server fault contracts 11/11 (local injected failures)\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
