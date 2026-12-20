#include <Workers/Workers.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <thread>
#include <fcntl.h>
#include <unistd.h>
#include <sched.h>
#include <sys/wait.h>
using namespace Workers;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
using Mask=std::vector<std::size_t>;
static Mask actual() {
    cpu_set_t set; CHECK(sched_getaffinity(0,sizeof(set),&set)==0);
    Mask result; for(std::size_t i=0;i<CPU_SETSIZE;++i) if(CPU_ISSET(i,&set)) result.push_back(i); return result;
}
struct Handler : syerror::TypedErrorHandlerDelegate<AffinityDiagnostic> {
    std::vector<AffinityWarning> warnings;
    void callback(AffinityDiagnostic& d) override { warnings.push_back(d.details); }
};
int main(int argc,char** argv) {
    if(argc>1) {
        if(std::string_view(argv[1])=="unexpected") { int fd=open(argv[2],O_CREAT|O_WRONLY,0600); if(fd>=0) close(fd); return 99; }
        CHECK(argc==4); CHECK(actual()==Mask{std::stoul(argv[1])});
        CHECK(fcntl(std::stoi(argv[2]),F_GETFD)==-1 && errno==EBADF);
        CHECK(std::string_view(argv[3])=="argument with spaces"); return 0;
    }
    const auto inherited=actual(); CHECK(!inherited.empty()); const auto cpu=inherited.front();
    std::size_t unavailable=CPU_SETSIZE;
    std::jthread probe([&]{for(std::size_t i=0;i<CPU_SETSIZE;++i) {
        if(std::find(inherited.begin(),inherited.end(),i)!=inherited.end()) continue;
        cpu_set_t set; CPU_ZERO(&set); CPU_SET(i,&set);
        if(sched_setaffinity(0,sizeof(set),&set)!=0) { unavailable=i; break; }
    }}); probe.join(); CHECK(unavailable<CPU_SETSIZE);
    auto handler=std::make_shared<Handler>(); Components options; options.error_handlers=std::make_shared<syerror::DelegateList>(); CHECK(options.error_handlers->add(handler));
    execution::Runtime rt(std::move(options));
    auto host=rt.create_worker({rt.root(),{}, {}}); CHECK(host); CHECK(rt.start(*host));
    const auto self=std::filesystem::absolute(argv[0]);
    int fd=open("/dev/null",O_RDONLY); CHECK(fd>=0); int sentinel=fcntl(fd,F_DUPFD,100); CHECK(sentinel>=100); close(fd);
    auto make=[&](Mask mask,bool strict,std::filesystem::path exe,std::vector<std::string> args) {
        return rt.create_worker({rt.root(),{.placement=Placement::child,.executable=exe.string(),.affinity=std::move(mask),.arguments=std::move(args),.strict_affinity=strict},{}});
    };
    auto wait=[&](auto id){auto deadline=std::chrono::steady_clock::now()+3s; do { auto exit=rt.process_exit(id); CHECK(exit); if(*exit) return **exit; std::this_thread::sleep_for(1ms); } while(std::chrono::steady_clock::now()<deadline); std::abort();};
    Mask partial{cpu,unavailable};
    auto child=make(partial,false,self,{std::to_string(cpu),std::to_string(sentinel),"argument with spaces"}); CHECK(child);
    CHECK(rt.start(*child)); CHECK(rt.requested_affinity(*child).value()==partial); auto report=rt.affinity_report(*child); CHECK(report && report->members==std::vector<Mask>{{cpu}} && report->warnings.size()==1); CHECK(handler->warnings.size()==1);
    CHECK(wait(*child).exit_code==0); CHECK(rt.stop(*child)); CHECK(rt.start(*child)); CHECK(wait(*child).exit_code==0); CHECK(rt.stop(*child)); CHECK(rt.remove(*child)); CHECK(handler->warnings.size()==2);
    CHECK(fcntl(sentinel,F_GETFD)>=0); close(sentinel);
    auto marker=std::filesystem::temp_directory_path()/("workers-u07-"+std::to_string(getpid())); CHECK(!std::filesystem::exists(marker));
    for(auto mask : {partial,Mask{unavailable}}) {
        auto rejected=make(mask,mask==partial,self,{"unexpected",marker.string()}); CHECK(rejected); CHECK(!rt.start(*rejected)); CHECK(rt.remove(*rejected)); CHECK(!std::filesystem::exists(marker));
    }
    auto missing=make({cpu},true,"/nonexistent/workers-u07",{}); CHECK(missing); CHECK(!rt.start(*missing)); CHECK(rt.remove(*missing));
    auto malformed=make({cpu},true,std::string("/bin/true\0x",11),{}); CHECK(malformed); CHECK(!rt.start(*malformed)); CHECK(rt.remove(*malformed));
    auto normal=make({},false,"/bin/true",{}); CHECK(normal); CHECK(rt.start(*normal)); CHECK(wait(*normal).exit_code==0); CHECK(rt.affinity_report(*normal)->members==std::vector<Mask>{inherited}); CHECK(rt.stop(*normal)); CHECK(rt.remove(*normal));
    CHECK(actual()==inherited); CHECK(rt.stop(*host)); CHECK(rt.remove(*host)); CHECK(rt.close());
    int status{}; CHECK(waitpid(-1,&status,WNOHANG)==-1 && errno==ECHILD);
}
