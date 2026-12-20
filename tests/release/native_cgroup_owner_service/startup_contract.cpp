// Installed demo service refusal controls, no operation or workload launch.
#include "../native_operational/subprocess.hpp"
#include <iostream>
using namespace native_operational;
int main(int argc,char** argv){
    try{
        require(argc==3,"usage: startup_contract APP CHILD");
        auto app=std::filesystem::canonical(argv[1]),child=std::filesystem::canonical(argv[2]);
        require(app.filename()=="secure_sandbox"&&child.filename()=="secure_sandbox_child"&&app.parent_path()==child.parent_path(),"fixed paired executables required");
        auto pid=num(getpid()),uid=num(geteuid()),gid=num(getegid());
        auto observe=[&](std::vector<std::string> args,int rc,const std::string& msg,int fd=-1){args.insert(args.begin(),"--owner-serve");expect(run(app.string(),args,fd),rc,msg,"owner service startup",false);};
        {Pair s(SOCK_SEQPACKET);require(shutdown(s.first.value,SHUT_WR)==0,"EOF setup");observe({num(s.second.value),pid,uid,gid,child.string()},1,"owner service status=denied errno=71\n",s.second.value);}
        std::cout<<"PASS: original startup RED now recognizes service and rejects EOF\n";
        for(const auto& args:std::vector<std::vector<std::string>>{{},{"2",pid,uid,gid,child.string()},{"-1",pid,uid,gid,child.string()},{"9999999999999999999",pid,uid,gid,child.string()},{"3","0",uid,gid,child.string()}})observe(args,2,"Usage: secure_sandbox");
        std::cout<<"PASS: invalid startup parameters 5/5\n";
        {Fd f(open("/dev/null",O_RDONLY|O_CLOEXEC));
            observe({num(f.value),pid,uid,gid,child.string()},1,"owner service status=denied errno=88\n",f.value);
            observe({num(f.value),pid,uid,gid,app.string()},1,"owner service requires paired sandbox child\n",f.value);
            observe({num(f.value),pid,geteuid()==0?"1":"0",gid,child.string()},1,"owner service requester identity not permitted\n",f.value);}
        std::cout<<"PASS: invalid endpoint, nonpaired child and different UID rejected\n";
        {Pair s(SOCK_SEQPACKET);int one=1;require(setsockopt(s.second.value,SOL_SOCKET,SO_PASSCRED,&one,sizeof one)==0,"credential observation setup");
            require(send(s.first.value,"INVALID",7,MSG_NOSIGNAL)==7,"test request");observe({num(s.second.value),pid,uid,gid,child.string()},1,"owner service status=denied errno=71\n",s.second.value);
            char buffer[128];auto n=recv(s.first.value,buffer,sizeof buffer,MSG_DONTWAIT);require(n==0||(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK)),"invalid request received reply");}
        std::cout<<"PASS: malformed request denied without operation\nPASS: owner service startup and refusal controls 10/10\n";return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 9;}
}
