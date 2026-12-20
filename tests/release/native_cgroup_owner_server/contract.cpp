#include <Workers/runtime/native_cgroup_owner_server.hpp>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace Workers::runtime;
using namespace std::chrono_literals;
using S=OwnerLaunchStatus;
namespace {
void check(bool v,const char* why){if(!v)throw std::runtime_error(why);}
bool eq(OwnerLaunchResult r,S s,int e){return r.status==s&&r.error==e;}
OwnerSocketPeer self(){return {getpid(),geteuid(),getegid()};}
struct Pair {int fd[2]{-1,-1}; explicit Pair(int type=SOCK_SEQPACKET){check(socketpair(AF_UNIX,type|SOCK_CLOEXEC,0,fd)==0,"socketpair");}~Pair(){for(int f:fd)if(f>=0)close(f);}void drop(int i){close(fd[i]);fd[i]=-1;}};
struct Operation final:OwnerLaunchOperation {
  std::atomic<int> calls{0};OwnerLaunchResult result{S::completed,0};
  std::chrono::milliseconds delay{0};int disconnect_fd=-1;
  OwnerLaunchResult execute(std::chrono::steady_clock::time_point deadline) noexcept override {
    ++calls;
    if(std::chrono::steady_clock::now()>=deadline)return {S::failed,ETIMEDOUT};
    if(delay.count())std::this_thread::sleep_for(delay);
    if(disconnect_fd>=0)shutdown(disconnect_fd,SHUT_RDWR);
    return result;
  }
};
constexpr std::array<unsigned char,5> req{'W','O','L','1',1};
void send_request(int fd){check(send(fd,req.data(),req.size(),MSG_NOSIGNAL)==5,"send request");}
void exchange(OwnerLaunchResult given,OwnerLaunchResult wanted){
  Pair p;Operation op;op.result=given;
  NativeCgroupOwnerServer owner(p.fd[1],self(),op,2s);
  NativeCgroupOwnerSocket client(p.fd[0],self(),2s);
  OwnerLaunchResult r{};std::thread t([&]{r=owner.serve_once();});
  auto c=client.request_launch();t.join();
  check(eq(r,wanted.status,wanted.error)&&eq(c,wanted.status,wanted.error)&&op.calls==1,"exchange result");
  check(eq(owner.serve_once(),S::denied,EALREADY)&&op.calls==1,"server reused");
}
void named(const char* x){std::cout<<"PASS: "<<x<<'\n';}
}
int main(){try{
  exchange({S::completed,0},{S::completed,0});named("client and server completed one shot");
  for(auto s:{S::denied,S::failed,S::indeterminate}){exchange({s,EACCES},{s,EACCES});}named("owner reports denial failure uncertainty");
  exchange({S::completed,1},{S::indeterminate,EPROTO});exchange({S::denied,0},{S::indeterminate,EPROTO});exchange({static_cast<S>(99),0},{S::indeterminate,EPROTO});named("invalid owner results rejected");
  {Pair p;Operation o;auto peer=self();++peer.pid;NativeCgroupOwnerServer s(p.fd[1],peer,o,1s);send_request(p.fd[0]);check(eq(s.serve_once(),S::denied,EPROTO)&&o.calls==0,"wrong requester");}named("wrong requester rejected");
  for(int n:{0,1,6}){Pair p;Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);std::array<unsigned char,6> b{'W','O','L','1',1,0};check(send(p.fd[0],b.data(),n,MSG_NOSIGNAL)==n,"malformed send");check(eq(s.serve_once(),S::denied,EPROTO)&&o.calls==0,"malformed packet accepted");}named("short and oversized requests rejected");
  {Pair p;Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);auto b=req;b[4]=2;check(send(p.fd[0],b.data(),b.size(),MSG_NOSIGNAL)==5,"wrong opcode send");check(eq(s.serve_once(),S::denied,EPROTO)&&o.calls==0,"wrong opcode");}named("unknown operation rejected");
  {Pair p;Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);auto count=[] {return std::distance(std::filesystem::directory_iterator("/proc/self/fd"),std::filesystem::directory_iterator{});};auto before=count();auto b=req;iovec i{b.data(),b.size()};alignas(cmsghdr) unsigned char cbuf[CMSG_SPACE(sizeof(int))]{};msghdr m{};m.msg_iov=&i;m.msg_iovlen=1;m.msg_control=cbuf;m.msg_controllen=sizeof(cbuf);auto*c=CMSG_FIRSTHDR(&m);c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(int));std::memcpy(CMSG_DATA(c),&p.fd[0],sizeof(int));check(sendmsg(p.fd[0],&m,MSG_NOSIGNAL)==5,"fd send");check(eq(s.serve_once(),S::denied,EPROTO)&&o.calls==0&&before==count(),"fd accepted/leaked");}named("unsolicited descriptor rejected and closed");
  {Pair p(SOCK_STREAM);Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);check(eq(s.serve_once(),S::denied,EPROTOTYPE)&&o.calls==0,"stream accepted");}named("wrong transport denied");
  {Pair p;Operation o;NativeCgroupOwnerServer a(-1,self(),o,1s),b(p.fd[1],self(),o,0ms),c(p.fd[1],self(),o,301s);check(eq(a.serve_once(),S::denied,EINVAL)&&eq(b.serve_once(),S::denied,EINVAL)&&eq(c.serve_once(),S::denied,EINVAL),"invalid setup");int f=open("/dev/null",O_RDONLY|O_CLOEXEC);check(f>=0,"file");NativeCgroupOwnerServer d(f,self(),o,1s);check(eq(d.serve_once(),S::denied,ENOTSOCK),"not socket");close(f);NativeCgroupOwnerServer e(f,self(),o,1s);check(eq(e.serve_once(),S::denied,EBADF)&&o.calls==0,"closed fd");}named("invalid setup denied");
  {Pair p;Operation o;{NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);}check(fcntl(p.fd[1],F_GETFD)>=0,"borrowed closed");}named("borrowed descriptor preserved");
  {Pair p;Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,20ms);auto now=std::chrono::steady_clock::now();check(eq(s.serve_once(),S::failed,ETIMEDOUT)&&o.calls==0&&std::chrono::steady_clock::now()-now<2s,"request deadline");}named("no request deadline");
  {Pair p;Operation o;o.delay=60ms;NativeCgroupOwnerServer s(p.fd[1],self(),o,20ms);send_request(p.fd[0]);check(eq(s.serve_once(),S::indeterminate,ETIMEDOUT)&&o.calls==1,"late result");}named("late owner result indeterminate");
  {Pair p;Operation o;o.disconnect_fd=p.fd[0];NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);send_request(p.fd[0]);auto r=s.serve_once();check(r.status==S::indeterminate&&r.error>0&&o.calls==1,"delivery failure");}named("delivery failure after operation indeterminate");
  {Pair p;Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);send_request(p.fd[0]);OwnerLaunchResult r{};std::thread t([&]{r=s.serve_once();});auto q=s.serve_once();t.join();check(o.calls==1&&((eq(r,S::completed,0)&&eq(q,S::denied,EALREADY))||(eq(q,S::completed,0)&&eq(r,S::denied,EALREADY))),"parallel serve");}named("concurrent serve is one shot");
  {Pair p;Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);pid_t ch=fork();check(ch>=0,"fork");if(ch==0)_exit(eq(s.serve_once(),S::denied,EPERM)&&o.calls==0?0:1);int status;check(waitpid(ch,&status,0)==ch&&WIFEXITED(status)&&WEXITSTATUS(status)==0&&o.calls==0,"fork denial");}named("inherited server denied after fork");
  {Pair p;Operation o;int gate[2];check(pipe2(gate,O_CLOEXEC)==0,"gate");auto peer=self();pid_t ch=fork();check(ch>=0,"fork");if(ch==0){close(gate[1]);p.drop(1);char c;if(read(gate[0],&c,1)!=1)_exit(2);close(gate[0]);NativeCgroupOwnerSocket client(p.fd[0],peer,2s);_exit(eq(client.request_launch(),S::completed,0)?0:3);}close(gate[0]);p.drop(0);NativeCgroupOwnerServer s(p.fd[1],{ch,geteuid(),getegid()},o,2s);check(write(gate[1],"G",1)==1,"release");close(gate[1]);auto r=s.serve_once();int status;check(waitpid(ch,&status,0)==ch&&WIFEXITED(status)&&WEXITSTATUS(status)==0&&eq(r,S::completed,0)&&o.calls==1,"separate process");}named("distinct requester process authenticated");
  {Pair p;Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);pid_t ch=fork();check(ch>=0,"fork sender");if(ch==0)_exit(send(p.fd[0],req.data(),req.size(),MSG_NOSIGNAL)==5?0:1);auto r=s.serve_once();int status;check(waitpid(ch,&status,0)==ch&&WIFEXITED(status)&&WEXITSTATUS(status)==0&&eq(r,S::denied,EPROTO)&&o.calls==0,"unexpected sender accepted");}named("different request sender rejected by kernel credentials");
  {Pair p;Operation o;NativeCgroupOwnerServer s(p.fd[1],self(),o,1s);auto count=[] {return std::distance(std::filesystem::directory_iterator("/proc/self/fd"),std::filesystem::directory_iterator{});};auto before=count();auto b=req;iovec i{b.data(),b.size()};std::array<int,12> fds{};fds.fill(p.fd[0]);alignas(cmsghdr) unsigned char cbuf[CMSG_SPACE(sizeof(fds))]{};msghdr m{};m.msg_iov=&i;m.msg_iovlen=1;m.msg_control=cbuf;m.msg_controllen=sizeof(cbuf);auto*c=CMSG_FIRSTHDR(&m);c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(fds));std::memcpy(CMSG_DATA(c),fds.data(),sizeof(fds));check(sendmsg(p.fd[0],&m,MSG_NOSIGNAL)==5,"truncation send");check(eq(s.serve_once(),S::denied,EPROTO)&&o.calls==0&&before==count(),"truncated rights accepted/leaked");}named("truncated descriptor message rejected without leak");
  std::cout<<"PASS: production owner server contracts 18/18\n";return 0;
}catch(const std::exception&e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
