// Installed example CLI refusal controls. No policy operations or workload launch.
#include "../native_operational/subprocess.hpp"
#include <iostream>
using namespace native_operational;
int main(int argc,char** argv){
    try{
        require(argc==2,"usage: cli_contract APP");
        auto app=std::filesystem::canonical(argv[1]).string();
        const auto pid=num(getpid()),uid=num(geteuid()),gid=num(getegid());
        auto launch=[&](std::vector<std::string> args,int fd=-1){args.insert(args.begin(),"--owner-launch");return run(app,args,fd,4);};
        auto invalid=[&](const std::string& label,std::vector<std::string> args){auto r=launch(args);require(r.rc==2&&r.out.empty()&&r.err.starts_with("Usage: secure_sandbox <child-executable> "),label+": "+r.err);std::cout<<"PASS: "<<label<<'\n';};
        invalid("missing arguments",{});invalid("extra arguments",{"3",pid,uid,gid,"extra"});
        invalid("standard descriptor",{"2",pid,uid,gid});invalid("negative descriptor",{"-1",pid,uid,gid});
        invalid("descriptor trailing characters",{"3x",pid,uid,gid});invalid("descriptor overflow",{"999999999999999999999",pid,uid,gid});
        invalid("zero owner PID",{"3","0",uid,gid});invalid("negative owner UID",{"3",pid,"-1",gid});invalid("invalid owner GID",{"3",pid,uid,"4294967295"});
        auto denied=[&](const Result& r,int error,const std::string& label){expect(r,1,"Secure Sandbox: owner launch status=denied errno="+num(error)+"\n",label);std::cout<<"PASS: "<<label<<'\n';};
        denied(launch({"2147483647",pid,uid,gid}),EBADF,"unavailable descriptor");
        Fd file(open("/dev/null",O_RDONLY|O_CLOEXEC));denied(launch({num(file.value),pid,uid,gid},file.value),ENOTSOCK,"non-socket descriptor");
        Pair sockets(SOCK_SEQPACKET);auto r=launch({num(sockets.second.value),num(getpid()+1),uid,gid},sockets.second.value);
        char buffer[1024]; auto received=recv(sockets.first.value,buffer,sizeof buffer,MSG_DONTWAIT);
        require(received==0||(received<0&&(errno==EAGAIN||errno==EWOULDBLOCK)),"unexpected request");
        denied(r,EPERM,"wrong expected peer, no request");
        std::cout<<"PASS: owner CLI refusal controls 12/12\n";return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
