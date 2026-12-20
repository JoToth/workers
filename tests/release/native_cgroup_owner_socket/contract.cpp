#include <Workers/runtime/native_cgroup_owner_socket.hpp>
#include <algorithm>
#include <array>
#include <filesystem>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace Workers::runtime;
using namespace std::chrono_literals;
using S = OwnerLaunchStatus;
namespace {
using Packet = std::array<unsigned char, 9>;
constexpr std::array<unsigned char, 5> request{'W','O','L','1',1};
constexpr Packet ok{'W','O','L','1',0,0,0,0,0};
void check(bool v, const char* message) { if (!v) throw std::runtime_error(message); }
struct Pair {
  int fd[2]{-1,-1};
  explicit Pair(int type=SOCK_SEQPACKET) { check(::socketpair(AF_UNIX,type|SOCK_CLOEXEC,0,fd)==0,"socketpair"); }
  ~Pair(){ for(int f:fd) if(f>=0) ::close(f); }
  void close(int i){ ::close(fd[i]); fd[i]=-1; }
};
OwnerSocketPeer self(){ return {::getpid(),::geteuid(),::getegid()}; }
bool equal(OwnerLaunchResult r,S s,int e){return r.status==s && r.error==e;}
bool read_request(int fd) {
  pollfd p{fd,POLLIN,0}; if(::poll(&p,1,1000)!=1) return false;
  std::array<unsigned char,6> b{};
  return ::recv(fd,b.data(),b.size(),0)==5 && std::equal(request.begin(),request.end(),b.begin());
}
void no_request(int fd){ pollfd p{fd,POLLIN,0}; check(::poll(&p,1,0)==0,"unexpected request"); }
void reply_case(const unsigned char* bytes, std::size_t n,S expected,int err){
  Pair p; NativeCgroupOwnerSocket a(p.fd[0],self(),1s);
  bool sent=false;
  std::thread owner([&]{ if(read_request(p.fd[1])) sent=::send(p.fd[1],bytes,n,MSG_NOSIGNAL)==static_cast<ssize_t>(n); });
  NativeCgroupOwnerLaunch session(a); auto r=session.launch(); owner.join();
  check(sent && equal(r,expected,err),"reply classification");
  check(equal(session.launch(),S::denied,EALREADY) && equal(a.request_launch(),S::denied,EALREADY),"one shot");
}
void named(const char* label){std::cout<<"PASS: "<<label<<'\n';}
}
int main(){try{
  reply_case(ok.data(),ok.size(),S::completed,0); named("authenticated completion and one shot");
  for(unsigned char kind=1; kind<=3; ++kind){auto b=ok;b[4]=kind;b[8]=EACCES;reply_case(b.data(),b.size(),kind==1?S::denied:kind==2?S::failed:S::indeterminate,EACCES);} named("owner denial, failure, uncertainty");
  {auto b=ok;b[0]='X';reply_case(b.data(),b.size(),S::indeterminate,EPROTO);b=ok;b[4]=9;reply_case(b.data(),b.size(),S::indeterminate,EPROTO);b=ok;b[8]=1;reply_case(b.data(),b.size(),S::indeterminate,EPROTO);b=ok;b[4]=1;reply_case(b.data(),b.size(),S::indeterminate,EPROTO);b=ok;b[4]=2;b[5]=255;reply_case(b.data(),b.size(),S::indeterminate,EPROTO);} named("invalid result encodings");
  reply_case(ok.data(),3,S::indeterminate,EPROTO); std::array<unsigned char,10> extra{};std::copy(ok.begin(),ok.end(),extra.begin());reply_case(extra.data(),extra.size(),S::indeterminate,EPROTO);named("short and oversized packets");
  {Pair p;auto peer=self();++peer.pid;NativeCgroupOwnerSocket a(p.fd[0],peer,1s);check(equal(a.request_launch(),S::denied,EPERM),"peer mismatch");no_request(p.fd[1]);}named("wrong peer rejected before request");
  {Pair p(SOCK_STREAM);NativeCgroupOwnerSocket a(p.fd[0],self(),1s);check(equal(a.request_launch(),S::denied,EPROTOTYPE),"wrong socket type");no_request(p.fd[1]);}named("wrong transport denied");
  {NativeCgroupOwnerSocket a(-1,self(),1s);check(equal(a.request_launch(),S::denied,EINVAL),"bad fd");Pair p;NativeCgroupOwnerSocket b(p.fd[0],self(),0ms);check(equal(b.request_launch(),S::denied,EINVAL),"zero timeout");NativeCgroupOwnerSocket c(p.fd[0],self(),301s);check(equal(c.request_launch(),S::denied,EINVAL),"long timeout");no_request(p.fd[1]);
    const int file=::open("/dev/null",O_RDONLY|O_CLOEXEC);check(file>=0,"open /dev/null");
    {NativeCgroupOwnerSocket d(file,self(),1s);check(equal(d.request_launch(),S::denied,ENOTSOCK),"not a socket");}
    ::close(file);{NativeCgroupOwnerSocket d(file,self(),1s);check(equal(d.request_launch(),S::denied,EBADF),"closed descriptor");}
    const int unconnected=::socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);check(unconnected>=0,"unconnected socket");
    {NativeCgroupOwnerSocket d(unconnected,self(),1s);check(equal(d.request_launch(),S::denied,ENOTCONN),"unconnected descriptor");}
    ::close(unconnected);
  }named("invalid setup denied");
  {Pair p;int borrowed=p.fd[0];{NativeCgroupOwnerSocket a(borrowed,self(),1s);}check(::fcntl(borrowed,F_GETFD)>=0,"borrowed fd closed");}named("borrowed descriptor preserved");
  {Pair p;NativeCgroupOwnerSocket a(p.fd[0],self(),30ms);auto start=std::chrono::steady_clock::now();auto r=a.request_launch();check(equal(r,S::indeterminate,ETIMEDOUT)&&std::chrono::steady_clock::now()-start<2s,"deadline");check(read_request(p.fd[1]),"timeout request");no_request(p.fd[1]);}named("bounded timeout, no retransmission");
  {Pair p;NativeCgroupOwnerSocket a(p.fd[0],self(),1s);p.close(1);auto r=a.request_launch();check(r.status==S::failed && r.error>0,"disconnected before send");}named("disconnection before send");
  {Pair p;NativeCgroupOwnerSocket a(p.fd[0],self(),1s);bool got=false;std::thread t([&]{got=read_request(p.fd[1]);p.close(1);});auto r=a.request_launch();t.join();check(got && r.status==S::indeterminate&&r.error>0,"disconnect after send");}named("disconnection after send is uncertain");
  {Pair p;NativeCgroupOwnerSocket a(p.fd[0],self(),1s);pid_t child=::fork();check(child>=0,"fork");if(child==0){auto r=a.request_launch();_exit(equal(r,S::denied,EPERM)?0:1);}int status;check(::waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0,"fork denial");no_request(p.fd[1]);}named("inherited client denied after fork");
  {Pair p;NativeCgroupOwnerSocket a(p.fd[0],self(),1s);pid_t child=::fork();check(child>=0,"fork");if(child==0){bool got=read_request(p.fd[1]);_exit(got&&::send(p.fd[1],ok.data(),ok.size(),MSG_NOSIGNAL)==9?0:1);}auto r=a.request_launch();int status;check(::waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0&&equal(r,S::indeterminate,EPROTO),"unexpected sender accepted");}named("reply sender mismatch rejected by kernel credentials");
  {Pair p;NativeCgroupOwnerSocket a(p.fd[0],self(),1s);auto count=[] { return std::distance(std::filesystem::directory_iterator("/proc/self/fd"),std::filesystem::directory_iterator{}); };const auto before=count();bool sent=false;std::thread t([&]{if(!read_request(p.fd[1]))return;alignas(cmsghdr) unsigned char cbuf[CMSG_SPACE(sizeof(int))]{};auto b=ok;iovec iov{b.data(),b.size()};msghdr m{};m.msg_iov=&iov;m.msg_iovlen=1;m.msg_control=cbuf;m.msg_controllen=sizeof(cbuf);auto* c=CMSG_FIRSTHDR(&m);c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(int));std::memcpy(CMSG_DATA(c),&p.fd[1],sizeof(int));sent=::sendmsg(p.fd[1],&m,MSG_NOSIGNAL)==9;});auto r=a.request_launch();t.join();check(sent&&equal(r,S::indeterminate,EPROTO)&&count()==before,"descriptor reply accepted or leaked");}named("unsolicited descriptor rejected");
  {Pair p;NativeCgroupOwnerSocket a(p.fd[0],self(),1s);bool sent=false;std::thread owner([&]{if(read_request(p.fd[1]))sent=::send(p.fd[1],ok.data(),ok.size(),MSG_NOSIGNAL)==9;});OwnerLaunchResult x{},y{};std::thread first([&]{x=a.request_launch();});y=a.request_launch();first.join();owner.join();check(sent&&((equal(x,S::completed,0)&&equal(y,S::denied,EALREADY))||(equal(y,S::completed,0)&&equal(x,S::denied,EALREADY))),"parallel request");no_request(p.fd[1]);}named("concurrent requests are one shot");
  {Pair p;const auto expected=self();pid_t child=::fork();check(child>=0,"fork");if(child==0){p.close(1);NativeCgroupOwnerSocket a(p.fd[0],expected,1s);_exit(equal(a.request_launch(),S::completed,0)?0:1);}p.close(0);const bool got=read_request(p.fd[1]);const bool sent=got&&::send(p.fd[1],ok.data(),ok.size(),MSG_NOSIGNAL)==9;int status;check(::waitpid(child,&status,0)==child&&sent&&WIFEXITED(status)&&WEXITSTATUS(status)==0,"distinct process success");}named("authenticated distinct-process owner");
  std::cout<<"PASS: production owner socket contracts 16/16\n";
  return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
