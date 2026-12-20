#pragma once
// Local test-only subprocess support. Never modifies host policy.
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace native_operational {
inline void require(bool ok, const std::string& msg) { if (!ok) throw std::runtime_error(msg); }
struct Fd {
    int value=-1;
    explicit Fd(int fd):value(fd){require(fd>=0,"descriptor creation");}
    Fd(const Fd&)=delete; Fd& operator=(const Fd&)=delete;
    ~Fd(){if(value>=0) close(value);}
};
struct Pair {
    Fd first, second;
    explicit Pair(int type):Pair(make(type)){}
private:
    struct Raw{int a,b;};
    static Raw make(int type){int p[2];require(socketpair(AF_UNIX,type|SOCK_CLOEXEC,0,p)==0,"socketpair");return {p[0],p[1]};}
    explicit Pair(Raw p):first(p.a),second(p.b){}
};
struct Result { int rc; std::string out,err; };
inline std::string read_file(FILE* file){
    require(fseek(file,0,SEEK_SET)==0,"seek subprocess capture");
    std::string result; char buf[4096]; size_t n;
    while((n=fread(buf,1,sizeof buf,file))!=0){result.append(buf,n);require(result.size()<=1024*1024,"oversized subprocess capture");}
    require(!ferror(file),"read subprocess capture");return result;
}
inline Result run(const std::string& app,const std::vector<std::string>& args,int inherited=-1,int seconds=5){
    struct FileCloser { void operator()(FILE* f) const noexcept { if(f) fclose(f); } };
    using File=std::unique_ptr<FILE,FileCloser>;
    File out(tmpfile()),err(tmpfile());require(out&&err,"tmpfile capture");
    std::vector<char*> argv{const_cast<char*>(app.c_str())};
    for(auto& a:args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid=fork();require(pid>=0,"fork");
    if(pid==0){
        if(dup2(fileno(out.get()),STDOUT_FILENO)<0||dup2(fileno(err.get()),STDERR_FILENO)<0)_exit(126);
        close(fileno(out.get())); close(fileno(err.get()));
        if(inherited>=0&&fcntl(inherited,F_SETFD,0)<0)_exit(126);
        execv(app.c_str(),argv.data());_exit(127);
    }
    struct Guard{pid_t pid;~Guard(){if(pid>0){kill(pid,SIGKILL);while(waitpid(pid,nullptr,0)<0&&errno==EINTR){}}}} guard{pid};
    int status=0; auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(seconds);
    while(true){
        auto n=waitpid(pid,&status,WNOHANG);if(n==pid){guard.pid=-1;break;}
        require(n==0||(n<0&&errno==EINTR),"waitpid");
        require(std::chrono::steady_clock::now()<deadline,"subprocess timeout");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    require(WIFEXITED(status),"subprocess did not exit normally");
    return {WEXITSTATUS(status),read_file(out.get()),read_file(err.get())};
}
inline std::string num(long long n){return std::to_string(n);}
inline void expect(const Result& r,int rc,const std::string& message,const std::string& label,bool exact=true){
    require(r.rc==rc&&r.out.empty()&&(exact?r.err==message:r.err.find(message)!=std::string::npos),label+": exit="+num(r.rc)+" stdout="+r.out+" stderr="+r.err);
}
} // namespace native_operational
