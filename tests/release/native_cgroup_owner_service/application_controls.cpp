// Installed demo/reference tests only. Never write cgroup state or grant privileges.
#include "../native_operational/subprocess.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/stat.h>
using namespace native_operational;
using namespace std::chrono;
using std::string;
namespace fs=std::filesystem;
namespace {
struct CloseFile{void operator()(FILE* f)const noexcept{if(f)fclose(f);}};
using File=std::unique_ptr<FILE,CloseFile>;
struct TempDir{fs::path path;TempDir(){char t[]="/tmp/workers-app-reference-XXXXXX";require(mkdtemp(t),"private temp directory");path=t;}~TempDir(){std::error_code e;fs::remove_all(path,e);}};
string read_text(const fs::path& path){std::ifstream in(path);require(bool(in),"read "+path.string());std::ostringstream o;o<<in.rdbuf();require(!in.bad(),"read failed");return o.str();}
string trim(string s){auto a=s.find_first_not_of(" \t\r\n");return a==string::npos?"":s.substr(a,s.find_last_not_of(" \t\r\n")-a+1);}
using Args=std::vector<string>;
using Env=std::map<string,string>;
class Process {
    File in{tmpfile()},out{tmpfile()},err{tmpfile()};pid_t pid_=-1;
public:
    Process(const string& app,const Args& args,const fs::path& cwd={},const string& input={},const Env& env={},int inherit=-1,bool remove_test_env=false){
        require(in&&out&&err,"capture files");require(fwrite(input.data(),1,input.size(),in.get())==input.size()&&fflush(in.get())==0&&fseek(in.get(),0,SEEK_SET)==0,"stdin fixture");
        std::vector<char*> argv{const_cast<char*>(app.c_str())};for(const auto& a:args)argv.push_back(const_cast<char*>(a.c_str()));argv.push_back(nullptr);
        pid_=fork();require(pid_>=0,"fork");if(pid_==0){
            if(setsid()<0||dup2(fileno(in.get()),0)<0||dup2(fileno(out.get()),1)<0||dup2(fileno(err.get()),2)<0)_exit(126);
            close(fileno(in.get()));close(fileno(out.get()));close(fileno(err.get()));
            if(!cwd.empty()&&chdir(cwd.c_str())!=0)_exit(126);
            if(remove_test_env){unsetenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");unsetenv("WORKERS_TEST_OWNER_FD");}
            for(const auto& [key,value]:env)if(setenv(key.c_str(),value.c_str(),1)!=0)_exit(126);
            if(inherit>=0&&fcntl(inherit,F_SETFD,0)<0)_exit(126);
            execvp(app.c_str(),argv.data());_exit(127);
        }
    }
    Process(const Process&)=delete;Process& operator=(const Process&)=delete;
    ~Process(){if(pid_>0){kill(-pid_,SIGKILL);kill(pid_,SIGKILL);while(waitpid(pid_,nullptr,0)<0&&errno==EINTR){}}}
    void resume_stopped(){auto deadline=steady_clock::now()+seconds(5);for(;;){int status=0;auto n=waitpid(pid_,&status,WUNTRACED|WNOHANG);if(n==pid_){if(!WIFSTOPPED(status)){pid_=-1;throw std::runtime_error("reference exited before stop");}require(WSTOPSIG(status)==SIGSTOP&&kill(pid_,SIGCONT)==0,"reference stop/resume");return;}require(n==0||(n<0&&errno==EINTR),"wait for stop");require(steady_clock::now()<deadline,"reference stop timeout");std::this_thread::sleep_for(milliseconds(10));}}
    Result collect(int seconds_limit){auto deadline=steady_clock::now()+seconds(seconds_limit);int status=0;for(;;){auto n=waitpid(pid_,&status,WNOHANG);if(n==pid_){pid_=-1;break;}require(n==0||(n<0&&errno==EINTR),"waitpid");require(steady_clock::now()<deadline,"subprocess timeout");std::this_thread::sleep_for(milliseconds(10));}require(WIFEXITED(status),"abnormal subprocess exit");return {WEXITSTATUS(status),read_file(out.get()),read_file(err.get())};}
};
Result call(const string& app,const Args& args,int limit=12,const fs::path& cwd={},const string& input={},const Env& env={},bool clear=false){Process p(app,args,cwd,input,env,-1,clear);return p.collect(limit);}
void outcome(const Result& r,int code,const string& out,const string& err,const string& label,bool substring=false){require(r.rc==code&&r.out==out&&(substring?r.err.find(err)!=string::npos:r.err==err),label+": exit="+num(r.rc)+" stdout="+r.out+" stderr="+r.err);}
using Status=std::map<string,string>;
Status status_of(const string& text){Status s;std::istringstream in(text);for(string l;std::getline(in,l);){auto p=l.find(':');if(p!=string::npos)s.emplace(l.substr(0,p),trim(l.substr(p+1)));}return s;}
int capability_result(const Status& s){if(s.at("NoNewPrivs")!="1")return 50;if(std::stoull(s.at("CapEff"),nullptr,16)||std::stoull(s.at("CapPrm"),nullptr,16))return 52;if(std::stoull(s.at("CapBnd"),nullptr,16)&(1ULL<<21))return 53;return 0;}
void references(const string& app,const string& child,const string& failure,const string& delay){
    TempDir tmp;auto present=tmp.path/"sentinel",absent=tmp.path/"absent";{std::ofstream f(present);f<<"fixture only\n";require(bool(f),"sentinel");}int count=0;
    auto verify=[&](const string& label,const string& bin,const Args& args,int code,const string& diagnostic="",const fs::path& cwd={},const string& input=""){
        auto r=call(bin,args,12,cwd,input);require(r.rc==code&&r.out.empty()&&(diagnostic.empty()||r.err.find(diagnostic)!=string::npos),label+": exit="+num(r.rc)+" stdout="+r.out+" stderr="+r.err);++count;std::cout<<"PASS: reference "<<label<<std::endl;};
    verify("missing executable rejected",app,{(tmp.path/"missing-executable").string()},1,"launch not enforced;");
    verify("nonzero child rejected",app,{failure},1,"unexpected child state");
    verify("nonterminating child rejected",app,{delay},1,"child observation timed out");
    verify("unavailable service endpoint rejected",app,{"--owner-serve","2147483647",num(getpid()),num(geteuid()),num(getegid()),child},1,"owner service descriptor errno="+num(EBADF));
    verify("probe missing mode",child,{},40);verify("probe unknown mode",child,{"unknown"},49);
    auto net=fs::read_symlink("/proc/self/ns/net").string();
    verify("same namespace rejected",child,{"namespace","net",net},41);
    verify("namespace comparator reference",child,{"namespace","net","not-the-observed-id"},0);
    verify("same network namespace rejected",child,{"combined-security",net,"/"},80);
    verify("missing namespace rejected",child,{"namespace","nonexistent-fixture",net},41);
    auto status=status_of(read_text("/proc/self/status"));
    verify("seccomp observation",child,{"seccomp"},status.at("Seccomp")=="2"?0:42);
    verify("no-new-privs observation",child,{"no-new-privs"},status.at("NoNewPrivs")=="1"?0:43);
    verify("capability observation reference",child,{"dropped-capabilities"},capability_result(status));
    for(auto [mode,code]:{std::pair{"forbidden-file",45},std::pair{"private-root-invisible",73},std::pair{"private-root-proc-alias",75}}){verify(string(mode)+" visible fixture rejected",child,{mode,present.string()},code);verify(string(mode)+" missing fixture accepted",child,{mode,absent.string()},0);}
    verify("relative visible fixture rejected",child,{"private-root-relative",present.filename().string()},74,"",tmp.path);
    verify("relative missing fixture accepted",child,{"private-root-relative",absent.filename().string()},0,"",tmp.path);
    struct stat st{};require(stat("/",&st)==0,"root stat");
    verify("same root rejected",child,{"private-root-different",std::to_string(st.st_dev),std::to_string(st.st_ino)},72);
    verify("different identity comparator reference",child,{"private-root-different",std::to_string(st.st_dev),std::to_string(st.st_ino+1)},0);
    verify("visible stdin rejected",child,{"private-root-fd-zero"},76,"",{},"fixture only");
    verify("empty stdin accepted",child,{"private-root-fd-zero"},0);
    verify("same working directory rejected",child,{"private-root-cwd"},78,"",tmp.path);
    verify("root working directory comparator reference",child,{"private-root-cwd"},0,"","/");
    verify("existing fixture unchanged",child,{"private-root-write",present.string()},0);require(read_text(present)=="fixture only\n","sentinel changed");
    verify("writable fixture correctly rejected",child,{"private-root-write",absent.string()},77);require(read_text(absent)=="leak","missing reference evidence");
    Fd listener(socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0));sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);socklen_t n=sizeof a;require(bind(listener.value,reinterpret_cast<sockaddr*>(&a),n)==0&&listen(listener.value,1)==0&&getsockname(listener.value,reinterpret_cast<sockaddr*>(&a),&n)==0,"loopback fixture");
    verify("reachable loopback rejected",child,{"network-loopback",num(ntohs(a.sin_port))},48);pollfd p{listener.value,POLLIN,0};require(poll(&p,1,3000)>0,"loopback evidence missing");Fd peer(accept4(listener.value,nullptr,nullptr,SOCK_CLOEXEC));
    require(count==30,"reference inventory");std::cout<<"PASS: application reference controls 30/30\n";
}
void observation(const string& child){auto observed=call("setpriv",{"--no-new-privs","--","cat","/proc/self/status"},5);require(observed.rc==0&&observed.err.empty(),"restricted reference state");auto s=status_of(observed.out);require(s.at("NoNewPrivs")=="1","reference NNP");outcome(call("setpriv",{"--no-new-privs","--",child,"dropped-capabilities"},5),capability_result(s),"","","capability observation");std::cout<<"PASS: restricted reference capability observation\n";Process p(child,{"sandbox-fork-limit"});p.resume_stopped();outcome(p.collect(5),90,"","","ordinary fork reference");std::cout<<"PASS: ordinary fork reference rejected and reaped\nPASS: application observation controls 2/2 (reference only)\n";}
void no_orphans(){auto deadline=steady_clock::now()+seconds(5);bool found=false;for(;;){int status=0;auto n=waitpid(-1,&status,WNOHANG);if(n>0){found=true;continue;}if(n<0&&errno==ECHILD)break;if(n<0&&errno==EINTR)continue;require(n==0&&steady_clock::now()<deadline,"live adopted child after application exit");std::this_thread::sleep_for(milliseconds(10));}require(!found,"application left adopted children");}
void faults(const string& app,const string& child,const string& shim){require(prctl(PR_SET_CHILD_SUBREAPER,1,0,0,0)==0,"test subreaper");const string marker="TEST: observation wait fault injected\n";for(string mode:{"interrupted","error"}){auto r=call(app,{child},12,{},"",{{"LD_PRELOAD",shim},{"WORKERS_TEST_OBSERVATION_FAULT",mode}});if(mode=="interrupted")outcome(r,0,"seccomp_denied=1 child_reaped=1\n",marker,mode);else outcome(r,1,"",marker+"Secure Sandbox: waitid errno="+num(EIO)+"\n",mode);no_orphans();std::cout<<"PASS: observation "<<mode<<", child cleanup verified\n";}std::cout<<"PASS: observation wait faults 2/2 (coverage only)\n";}
fs::path membership(){std::istringstream in(read_text("/proc/self/cgroup"));fs::path result;for(string l;std::getline(in,l);)if(l.starts_with("0::/")){require(result.empty(),"duplicate membership");fs::path p=l.substr(3);for(auto& part:p)require(part!="..","invalid membership");result=fs::path("/sys/fs/cgroup")/p.relative_path();}require(!result.empty(),"missing unified membership");return result;}
std::vector<pid_t> members(const fs::path& p){std::istringstream in(read_text(p/"cgroup.procs"));std::vector<pid_t> v;for(pid_t n;in>>n;)v.push_back(n);require(in.eof(),"invalid cgroup.procs");std::sort(v.begin(),v.end());return v;}
struct Snapshot{std::vector<pid_t> pids;std::vector<string> values,dirs;ino_t inode=0;bool operator==(const Snapshot&)const=default;};
Snapshot snapshot(const fs::path& p){Snapshot s;s.pids=members(p);for(auto key:{"cgroup.type","cgroup.controllers","cgroup.subtree_control","pids.max","memory.max","memory.high","memory.swap.max","cgroup.freeze"})s.values.push_back(trim(read_text(p/key)));for(auto& e:fs::directory_iterator(p))if(e.is_directory())s.dirs.push_back(e.path().filename().string());std::sort(s.dirs.begin(),s.dirs.end());struct stat st{};require(stat(p.c_str(),&st)==0,"cgroup stat");s.inode=st.st_ino;return s;}
fs::path delegated(const fs::path& root){auto env=getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");require(env&&*env,"missing delegated test scope");auto base=fs::canonical(env);require(geteuid()!=0&&root.parent_path()==base&&members(root)==std::vector<pid_t>{getpid()},"fresh delegated runner required");return base;}
void bootstrap(const string& mode,const string& app,const string& child){auto root=membership();if(mode=="host"){auto base=delegated(root);auto before=snapshot(root),parent=snapshot(base);outcome(call(app,{child,"--limits"},12,{},"",{},true),1,"","Secure Sandbox: native bootstrap errno="+num(EBUSY)+" rollback errno=0\n","bootstrap refusal");require(membership()==root&&snapshot(root)==before&&snapshot(base)==parent&&members(root)==std::vector<pid_t>{getpid()},"fixture changed");}else{require(mode=="local"&&geteuid()==0,"local root refusal required");outcome(call(app,{child,"--limits"},12,{},"",{},true),1,"","Secure Sandbox: native bootstrap errno="+num(EPERM)+" rollback errno=0\n","bootstrap refusal");require(membership()==root,"membership changed");}std::cout<<"PASS: native bootstrap refusal, requester unchanged\n";}
void diagnostic(const string& bin){auto root=membership(),base=delegated(root);auto before=snapshot(root),parent=snapshot(base);auto r=call(bin,{"diagnostic-exception"},15,{},"",{},true);outcome(r,0,"PASS: owner diagnostic exception contained (reference only)\n","","diagnostic exception");require(membership()==root&&snapshot(root)==before&&snapshot(base)==parent,"fixture changed");std::cout<<r.out<<"PASS: diagnostic exception fixture unchanged\n";}
void idle(const string& app,const string& child){Pair s(SOCK_SEQPACKET);auto start=steady_clock::now();Process p(app,{"--owner-serve",num(s.second.value),num(getpid()),num(geteuid()),num(getegid()),child},{},"",{},s.second.value);close(s.second.value);s.second.value=-1;outcome(p.collect(40),1,"","Secure Sandbox: owner service status=failed errno="+num(ETIMEDOUT)+"\n","idle owner");pollfd fd{s.first.value,POLLIN,0};char ch;require(steady_clock::now()-start>=seconds(29)&&poll(&fd,1,2000)>0&&recv(s.first.value,&ch,1,MSG_DONTWAIT)==0,"deadline or channel cleanup");std::cout<<"PASS: idle owner service failed at real deadline without request\n";}
}
int main(int argc,char** argv){try{require(argc>=2,"mode required");string mode=argv[1];auto path=[&](int i){return fs::canonical(argv[i]).string();};if(mode=="references"&&argc==6)references(path(2),path(3),path(4),path(5));else if(mode=="observation"&&argc==3)observation(path(2));else if(mode=="faults"&&argc==5)faults(path(2),path(3),path(4));else if(mode=="bootstrap"&&argc==5)bootstrap(argv[2],path(3),path(4));else if(mode=="diagnostic"&&argc==3)diagnostic(path(2));else if(mode=="idle"&&argc==4)idle(path(2),path(3));else throw std::runtime_error("invalid arguments");return 0;}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 9;}}
