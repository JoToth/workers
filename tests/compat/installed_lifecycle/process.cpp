#include <Workers/process/process_worker.hpp>
#include <Workers/process/process_pool.hpp>
#include "resource_snapshot.hpp"
#include <cstdlib>
#include <iostream>
#include <string_view>
using namespace lifecycle;
using namespace Workers::process;
namespace {
struct Fixture {
    std::filesystem::path dir;
    Fixture() {
        auto pattern=(std::filesystem::temp_directory_path()/"workers-installed-lifecycle-XXXXXX").string();
        require(mkdtemp(pattern.data())!=nullptr,"cannot create private PID fixture"); dir=pattern;
    }
    ~Fixture() { std::error_code ec; std::filesystem::remove_all(dir,ec); }
};
ProcessSpec spec(std::string arg,const std::filesystem::path& report) {
    ProcessSpec s; s.executable=std::filesystem::canonical("/proc/self/exe");
    s.arguments={std::move(arg),report.string()}; s.startup_timeout=3s; s.shutdown_timeout=3s; return s;
}
int child(std::string_view mode,const std::filesystem::path& report) {
    auto temp=report; temp+=".tmp";
    { std::ofstream out(temp); out<<getpid()<<' '<<getppid()<<'\n'; out.close(); require(bool(out),"child PID report failed"); }
    std::filesystem::rename(temp,report);
    if (mode=="--child-exit") return 17;
    std::this_thread::sleep_for(30s); return 0;
}
pid_t reported_pid(const std::filesystem::path& report) {
    const auto limit=std::chrono::steady_clock::now()+5s;
    while (!std::filesystem::exists(report) && std::chrono::steady_clock::now()<limit) std::this_thread::sleep_for(5ms);
    std::ifstream in(report); pid_t pid{}, parent{};
    require(bool(in>>pid>>parent) && pid>0 && parent==getpid(),"actual child PID/parent report missing"); return pid;
}
pid_t live_pid(const std::filesystem::path& report) {
    const auto pid=reported_pid(report); siginfo_t info{};
    require(waitid(P_PID,static_cast<id_t>(pid),&info,WEXITED|WNOHANG|WNOWAIT)==0 && !info.si_pid,
            "reported live child is not an owned running process"); return pid;
}
void worker_lifetime() {
    const auto before=resources(); no_children(); Fixture fixture;
    for(int i=0;i<3;++i) {
        auto report=fixture.dir/("exit-"+std::to_string(i)); pid_t pid{};
        { ProcessWorker worker(spec("--child-exit",report)); require(worker.state()==State::created,"wrong initial state");
          require(bool(worker.start()),"ordinary executable start failed"); pid=reported_pid(report);
          const auto limit=std::chrono::steady_clock::now()+5s;
          while (!worker.exit() && std::chrono::steady_clock::now()<limit) std::this_thread::sleep_for(5ms);
          auto e=worker.exit(); require(e && e->kind==ExitKind::exited && e->exit_code==17,"actual exit code lost");
          require(worker.state()==State::exited && !worker.start(),"single-use process lifetime violated");
          require(bool(worker.shutdown()) && bool(worker.shutdown()),"process shutdown not idempotent"); }
        reaped({pid}); restored(before);
        report=fixture.dir/("live-"+std::to_string(i));
        { ProcessWorker worker(spec("--child-live",report)); require(bool(worker.start()),"live executable start failed");
          pid=live_pid(report);
          // No explicit shutdown: the real installed worker destructor must retire its child.
        }
        reaped({pid}); restored(before);
    }
}
void pool_lifetime() {
    const auto before=resources(); no_children(); Fixture fixture;
    const auto p0=fixture.dir/"slot0",p1=fixture.dir/"slot1";
    ProcessPool pool({spec("--child-live",p0),spec("--child-live",p1)});
    std::optional<ProcessPool::SlotHandle> previous;
    for(int i=0;i<3;++i) {
        require(bool(pool.start()) && !pool.start(),"process pool start/duplicate start contract failed");
        auto a=pool.slot_handle(0), b=pool.slot_handle(1);
        require(a && b && pool.is_current(*a) && pool.is_current(*b),"active slot handles missing");
        require(!previous || (!pool.is_current(*previous) && a->generation!=previous->generation),"old slot generation revived");
        std::set<pid_t> owned{live_pid(p0),live_pid(p1)}; require(owned.size()==2,"expected two distinct pool children");
        require(bool(pool.shutdown()) && bool(pool.shutdown()),"pool shutdown not idempotent");
        require(!pool.is_current(*a) && !pool.is_current(*b) && !pool.slot_handle(0),"retired pool handles remain valid");
        reaped(owned); restored(before); previous=a;
        require(std::filesystem::remove(p0) && std::filesystem::remove(p1),"cannot retire child reports");
    }
}
}
int main(int argc,char** argv) {
    try {
        if(argc==3 && (std::string_view(argv[1])=="--child-exit" || std::string_view(argv[1])=="--child-live")) return child(argv[1],argv[2]);
        require(argc==2,"expected process test mode"); const std::string_view mode=argv[1];
        if (mode=="lifecycle_process_worker") worker_lifetime();
        else if (mode=="lifecycle_process_pool") pool_lifetime();
        else throw std::runtime_error("unknown mode");
        std::cout<<"PASS: "<<mode<<'\n'; return 0;
    } catch(const std::exception& e) {std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
