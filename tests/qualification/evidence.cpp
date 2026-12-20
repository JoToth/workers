#include "inventory.hpp"
#include "header_policy.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <stdexcept>
namespace fs=std::filesystem;
using std::string;
using std::vector;
void require(bool ok,const string& why){if(!ok) throw std::runtime_error(why);}
string read(const fs::path& p){std::ifstream in(p,std::ios::binary);require(bool(in),"cannot read "+p.string());std::ostringstream s;s<<in.rdbuf();require(!in.bad(),"read error "+p.string());return s.str();}
vector<string> lines(const string& s){std::istringstream in(s);vector<string> result;for(string l;std::getline(in,l);){if(!l.empty()&&l.back()=='\r')l.pop_back();result.push_back(l);}return result;}
vector<std::smatch> matches(const string& s,const std::regex& r){vector<std::smatch> v;for(auto i=std::sregex_iterator(s.begin(),s.end(),r);i!=std::sregex_iterator();++i)v.push_back(*i);return v;}
const auto multi=std::regex_constants::ECMAScript|std::regex_constants::multiline;
const std::regex diagnostic(R"(WARNING: ThreadSanitizer|FATAL: ThreadSanitizer|ERROR: (AddressSanitizer|LeakSanitizer)|runtime error:|SUMMARY: (ThreadSanitizer|AddressSanitizer|UndefinedBehaviorSanitizer))",std::regex::icase);
void clean(const string& s,const string& source="<fixture>") {
    std::smatch match;
    if (!std::regex_search(s,match,diagnostic)) return;
    const auto pos=static_cast<size_t>(match.position());
    const auto line=1+std::count(s.begin(),s.begin()+pos,'\n');
    const auto previous=pos?s.rfind('\n',pos-1):string::npos;
    const auto start=previous==string::npos?0:previous+1;
    const auto end=s.find('\n',pos);
    throw std::runtime_error("sanitizer diagnostic: "+source+":"+std::to_string(line)+": "+s.substr(start,end==string::npos?end:end-start));
}
void marker(const string& s,const string& m){auto l=lines(s);require(std::count(l.begin(),l.end(),m)==1,"missing or duplicate marker: "+m);}
const std::regex row(R"(^[ \t]*(?:([0-9]+)/([0-9]+) )?Test[ \t]+#[0-9]+: (\S+)[ \t]+\.+[ \t]+Passed[ \t]+[0-9.]+ sec[ \t]*\r?$)",multi);
const std::regex summary(R"(^100% tests passed, 0 tests failed out of ([0-9]+)[ \t]*\r?$)",multi);
void suite(const string& s,const Names& expected,int repeat=1){Names actual,wanted;std::multiset<std::pair<int,int>> numbered,indices;int i=0;for(auto& n:expected){for(int j=0;j<repeat;++j)wanted.insert(n);indices.emplace(++i,expected.size());}for(auto& m:matches(s,row)){actual.insert(m[3]);if(m[1].matched)numbered.emplace(std::stoi(m[1]),std::stoi(m[2]));}require(actual==wanted,"wrong successful test inventory");require(numbered==indices,"incorrect numbered CTest results");auto m=matches(s,summary);require(m.size()==1&&std::stoul(m[0][1])==expected.size(),"missing or ambiguous CTest summary");std::cout<<"PASS: exact executed CTest evidence ("<<expected.size()<<" targets, "<<repeat<<" repetitions)\n";}
void lasttest(const string& s,const Names& expected,const string& source="<fixture>"){clean(s,source);Names actual;for(auto& m:matches(s,std::regex(R"(^[ \t]*[0-9]+/[0-9]+ Testing: (\S+)[ \t]*\r?$)",multi)))actual.insert(m[1]);require(actual==expected&&matches(s,std::regex(R"(^Test Passed\.\r?$)",multi)).size()==expected.size()&&s.find("End testing:")!=string::npos&&s.find("Test Failed.")==string::npos,"incomplete LastTest.log");std::cout<<"PASS: complete LastTest.log, no sanitizer diagnostic\n";}
void verify(const string& kind,const string& s,const string& source="<fixture>"){clean(s,source);if(kind=="release"){suite(s,current_release);for(auto m:{"Release package/consumer gate PASSED (core)","Release package/consumer gate PASSED (process)","Release qualification PASSED: production core+process/TLS installs, real consumers, optimized CTest."})marker(s,m);}else if(kind=="coverage"){suite(s,current_coverage);auto m=matches(s,std::regex(R"(^Workers production line coverage: 100\.00% \(([0-9]+)/([0-9]+); uncovered: 0\)$)",multi));require(m.size()==1&&m[0][1]==m[0][2]&&std::stoul(m[0][1])==6919,"invalid production coverage count");marker(s,"Coverage gate PASSED");require(matches(s,std::regex(R"(^Coverage missing \.gcda audit PASSED: [0-9]+ missing objects, zero executable lines$)",multi)).size()==1&&!std::regex_search(s,std::regex(R"(^Coverage (gate|missing \.gcda audit) FAILED)",multi)),"invalid coverage or missing-gcda evidence");std::cout<<"PASS: production coverage "<<m[0][1]<<'/'<<m[0][2]<<" and missing-gcda audit\n";}else if(kind=="asan"||kind=="historical-asan")suite(s,kind=="asan"?current_asan:asan);else if(kind=="tsan"||kind=="historical-tsan"){const string sep="== TSan-instrumented runtime and concurrency contracts ==";auto p=s.find(sep);require(p!=string::npos&&s.find(sep,p+sep.size())==string::npos,"wrong TSan sections");suite(s.substr(0,p),kind=="tsan"?current_kernel:kernel);suite(s.substr(p+sep.size()),kind=="tsan"?current_tsan:tsan);}else if(kind=="stress-2"||kind=="stress-30"||kind=="stress-30-reuse"){vector<string> sections;string part;for(auto& l:lines(s)){if(l.starts_with("Test project ")){if(std::regex_search(part,summary))sections.push_back(part);part.clear();}part+=l+'\n';}if(std::regex_search(part,summary))sections.push_back(part);bool reuse=kind=="stress-30-reuse";require(sections.size()==(reuse?2:3),"wrong number of ordinary/stress CTest sections");size_t i=0;if(!reuse)suite(sections[i++],current_ordinary);int n=kind=="stress-2"?2:30;suite(sections[i++],Names{"workers_stress"},n);suite(sections[i],Names{"workers_process_lifecycle_stress"},n);}else throw std::runtime_error("unknown gate: "+kind);}
void policy(const string& s){for(auto [file,min]:{std::pair{"policy_launch.cpp",41},std::pair{"policy_launcher.cpp",59}}){auto m=matches(s,std::regex("^\\| `src/process/"+string(file).replace(string(file).find('.'),1,"\\.")+"` \\| ([0-9]+)/([0-9]+) \\| 100\\.00% \\|$",multi));require(m.size()==1&&m[0][1]==m[0][2]&&std::stoi(m[0][1])>=min,"missing or incomplete policy coverage evidence");std::cout<<"PASS: "<<file<<" production coverage "<<m[0][1]<<'/'<<m[0][2]<<'\n';}}
void focused(const string& kind,const fs::path& dir){size_t total=0;for(auto& [name,expected]:consumers.at(kind)){auto s=read(dir/("consumer-"+name+".log"));Names found;for(auto& l:lines(s)){if(l.starts_with("1: PASS: "))found.insert(l.substr(9));require(!l.starts_with("1: FAIL:")&&!l.starts_with("1: ERROR:"),"contradictory CTest success: "+name);}require(found==expected,"wrong group inventory: "+name);marker(s,"100% tests passed, 0 tests failed out of 1");total+=found.size();}if(kind=="policy"){const string m="PASS: exact malformed launcher configuration evidence (19/19 cases)";require(lines(read(dir/"launcher-configuration.log"))==vector<string>{m},"wrong launcher evidence");std::cout<<"PASS: exact installed policy evidence (22/22 groups, 2/2 link variants)\nPASS: exact lifecycle serialization evidence (3/3 groups)\n"<<m<<'\n';}else{const std::map<string,string> labels={{"startup","startup/lifecycle"},{"callback","callback/lifecycle"},{"restart","restart supervision"},{"cause","restart cause"}};std::cout<<"PASS: exact installed "<<labels.at(kind)<<" evidence ("<<total<<'/'<<total<<" groups, "<<(kind=="startup"?"5/5 consumers":"2/2 link variants")<<")\n";}}
void headers(const fs::path& old,const fs::path& current){auto a=old/"include/Workers",b=current/"include/Workers";require(fs::is_directory(a)&&fs::is_directory(b),"missing include/Workers");size_t n=0;for(auto& e:fs::recursive_directory_iterator(a)){if(!e.is_regular_file())continue;++n;auto rel=e.path().lexically_relative(a).generic_string();auto before=read(e.path()),after=read(b/rel);if(before==after)continue;auto p=header_policy.find(rel);require(p!=header_policy.end(),"unreviewed modification: "+rel);for(auto& [anchor,replacement]:p->second){auto pos=before.find(anchor);require(pos!=string::npos&&before.find(anchor,pos+anchor.size())==string::npos,"nonunique anchor: "+rel);before.replace(pos,anchor.size(),replacement);}require(before==after,"unreviewed modification: "+rel);}require(n>0,"baseline has no headers");std::cout<<"PASS: "<<n<<" historical public headers preserved; only enumerated additive declarations permitted\n";}
Names installed_inventory(const string& mode){
    const bool mqtt=mode.ends_with("-mqtt");
    const auto base=mqtt ? mode.substr(0, mode.size()-5) : mode;
    require(base=="core"||base=="process"||base=="tls"||base=="combined","unknown installed mode");
    Names expected={"core_consumer","legacy_core_consumer","target_process_presence","target_workers_process_presence","linux_elf_abi_epoch","unversioned_direct_link","unversioned_dlopen","target_policy_launcher_presence"};
    if(base=="process"||base=="combined")for(auto n:{"consumer_process","consumer_workers_process","native_bootstrap_consumer","native_owner_launch_consumer","native_owner_socket_consumer","native_owner_server_consumer"})expected.insert(n);
    if(base=="combined"&&!mqtt)expected.insert("git_fetchcontent_unversioned");
    if(mqtt)for(auto n:{"mqtt_factory_api","mqtt_installed_plain","mqtt_installed_tls"})expected.insert(n);
    return expected;
}
void installed(const string& mode,const string& log,const string& detail,const string& detail_source){
    auto expected=installed_inventory(mode);
    suite(log,expected);lasttest(detail,expected,detail_source);
    if(mode.ends_with("-mqtt")){
        marker(detail,"PASS: installed MQTT factory API and six exact library symbols");
        marker(detail,"PASS: installed MQTT plain binary and empty payload delivery; stop verified");
        marker(detail,"PASS: installed MQTT tls binary and empty payload delivery; stop verified");
    }
    std::cout<<"PASS: installed "<<mode<<' '<<expected.size()<<'/'<<expected.size()<<'\n';
}
using LifecycleGroups=std::map<string,Names>;
LifecycleGroups lifecycle_inventory(const string& mode){
    require(mode=="core"||mode=="combined","unknown lifecycle mode");
    LifecycleGroups groups;
    for(auto n:{"lifecycle_explicit","lifecycle_lazy","lifecycle_pool","lifecycle_exit_drain"})groups.emplace(n,Names{n});
    if(mode=="core")return groups;
    for(auto n:{"lifecycle_process_worker","lifecycle_process_pool"})groups.emplace(n,Names{n});
    for(auto& [name,expected]:consumers.at("startup"))groups.emplace(name,expected);
    groups.emplace("lifecycle_serialization",consumers.at("policy").at("lifecycle_serialization"));
    for(auto [kind,name]:{std::pair{"callback","callback_lifecycle"},std::pair{"restart","restart_supervision"},std::pair{"cause","restart_cause"}}){
        groups.emplace(name,consumers.at(kind).at(string(name)+"-static-first"));
        groups.emplace(string(name)+"_shared_first",consumers.at(kind).at(string(name)+"-shared-first"));
    }
    groups.emplace("hard_stop_failure",Names{"denied hard stop avoids blocking reap and retains ownership for retry"});
    groups.emplace("independent_exit",Names{"pending request sees exit without IPC EOF","partial frame sees exit without IPC EOF","idle child reaped without an API query","live slow frame remains intact"});
    groups.emplace("observation_recovery",Names{"interrupted exit observation has bounded retries","nonterminal status preserves ownership","uncertain initial observation refuses signal and preserves retry","uncertain graceful observation refuses TERM","uncertain post-TERM observation refuses hard stop"});
    groups.emplace("ownership_loss",Names{"lost ownership before shutdown","destructor refuses stale child identity","pending request sees ownership loss","lost ownership during graceful wait","lost ownership during TERM grace","hard-stop reap loss remains terminal"});
    groups.emplace("reap_deadline",Names{"reap deadline preserves ownership and retry","repeated EINTR does not extend reap deadline","terminal status collected within budget","invalid budgets and all three public worker APIs"});
    groups.emplace("shutdown_escalation",Names{"graceful shutdown does not escalate","graceful deadline then TERM","TERM handler exit code preserved","TERM grace then mandatory hard cleanup","legacy and explicit zero grace","invalid grace refused without mutation"});
    groups.emplace("termination_observation",Names{"actual normal exit at hard-stop boundary","actual other signal at hard-stop boundary","TERM send failure and mandatory reap"});
    groups.emplace("timeout_action",Names{"legacy and explicit termination","keep worker and late response","bounded abandoned slots and recovery","shutdown with outstanding timed-out work","invalid action and successful response","duplicate late response rejected"});
    return groups;
}
void lifecycle(const string& mode,const string& log,const string& detail,const string& source){
    const auto expected=lifecycle_inventory(mode);
    Names tests; for(auto& [name,groups]:expected)tests.insert(name);
    clean(log); suite(log,tests); lasttest(detail,tests,source);
    // Validate marker inventory within the originating test, not across the whole run.
    LifecycleGroups actual; string active; std::smatch m;
    const std::regex header(R"(^[ \t]*[0-9]+/[0-9]+ Testing: (\S+)[ \t]*$)");
    for(auto& line:lines(detail)){
        if(std::regex_match(line,m,header)){
            active=m[1]; require(actual.emplace(active,Names{}).second,"duplicate lifecycle test block");
        }else if(line.starts_with("PASS: ")){
            require(!active.empty(),"lifecycle marker outside test block"); actual.at(active).insert(line.substr(6));
        }else require(!line.starts_with("FAIL:")&&!line.starts_with("ERROR:"),"contradictory lifecycle verdict");
    }
    require(actual==expected,"missing, extra, duplicate or wrong-test lifecycle contract markers");
    size_t n=0; for(auto& [name,groups]:actual)n+=groups.size();
    std::cout<<"PASS: installed lifecycle "<<mode<<' '<<tests.size()<<'/'<<tests.size()<<" CTest contracts; "<<n<<'/'<<n<<" explicit result groups\n";
}
struct OperationStage { string name,label; int rc; };
const vector<OperationStage> operation_stages={
    {"build","fresh Release installed library and smoke consumer",0},
    {"configuration","sixteen installed security configuration cases",0},
    {"credentials","fresh short-lived demo credentials and CRL",0},
    {"unit","systemd unit static verification",0},
    {"transport","installed mTLS FIFO replay and ProcessWorker lifecycle",0},
    {"wrong-peer","expected rejection: wrong-peer",1},
    {"revoked","expected rejection: revoked",1},
    {"missing-crl","expected rejection: missing-crl",1},
    {"unsafe-key","expected rejection: unsafe-key",1},
    {"missing-child","expected rejection: missing-child",1},
    {"missing-delegation","expected rejection: missing-delegation",1},
    {"invalid-delegation","expected rejection: invalid-delegation",1},
    {"recovery","fresh transport startup after negative cases",0},
    {"delegated-service","actual delegated systemd service and kernel enforcement",0}
};
const Names config_cases={"process-binary-control","process-environment","process-executable","process-argument","process-directory","tls-valid-control","tls-anchor","tls-certificate","tls-key","tls-crl","isolation-fault-control","isolation-policy-validate","isolation-policy-register","isolation-private-root","isolation-executable","isolation-argument"};
const std::map<string,string> rejection_reasons={
    {"wrong-peer","mTLS authentication refused"},{"revoked","mTLS authentication refused"},
    {"missing-crl","credential missing or not a regular file"},{"unsafe-key","private key owner or permissions unsafe"},
    {"missing-child","process startup failed"},{"missing-delegation","explicit delegated cgroup root required"},
    {"invalid-delegation","delegated cgroup root rejected"}};
const string transport_marker="PASS mTLS CRL identity FIFO replay and teardown";
const string process_marker="PASS process startup IPC shutdown";
const string kernel_marker="PASS mandatory namespace seccomp cgroup policy limits teardown";
const vector<string> artifact_files={"install/lib/libWorkers.so.1.0.0","install/lib/libworkers_process.a","install/libexec/workers-deployment/workers_deployment_smoke","install/libexec/workers-deployment/workers_deployment_echo","install/libexec/workers-deployment/workers_deployment_kernel_probe","configuration/workers_security_config_contract","configuration/workers_security_config_echo_child"};
using OpsFiles=std::map<string,string>;
// CMake -P message() can wrap every result in terminal SGR (e.g. ESC[0m)
// even when CTest is collecting a log. Treat only SGR as presentation, never
// arbitrary terminal control sequences or invisible changes to result text.
string operation_plain(const string& raw){
    const std::regex sgr(R"(\x1b\[[0-9;]*m)");
    auto plain=std::regex_replace(raw,sgr,"");
    require(plain.find('\x1b')==string::npos,"unsupported terminal control in operational evidence");
    return plain;
}
void operational_config(const string& raw_ctest,const string& raw_last,const string& source){
    const auto ctest=operation_plain(raw_ctest), last=operation_plain(raw_last);
    clean(ctest,source); const Names ctest_names{"workers_security_config_contract"};
    suite(ctest,ctest_names); lasttest(last,ctest_names,source);
    Names cases;
    for(auto& line:lines(last)){
        if(line.starts_with("PASS "))cases.insert(line.substr(5));
        require(!line.starts_with("FAIL ")&&!line.starts_with("FAIL:")&&!line.starts_with("ERROR:"),"contradictory security configuration verdict");
    }
    require(cases==config_cases,"wrong security configuration case inventory");
    marker(last,"SUMMARY: 16 PASS, 0 FAIL (16 required)");
    std::cout<<"PASS: exact installed security configuration evidence (16/16)\n";
}
void operational(const OpsFiles& files,const string& run){
    auto get=[&](const string& name)->const string&{const auto& contents=files.at(name);clean(contents,run+"/"+name);return contents;};
    const auto& report=get("summary.txt"); marker(report,"Run: "+run); marker(report,"Overall: PASSED");
    vector<string> stages{"stage\tcontract\tobserved_exit"}; Names declared;
    for(auto& stage:operation_stages){
        stages.push_back(stage.name+'\t'+stage.label+'\t'+std::to_string(stage.rc));
        declared.insert("PASS "+stage.label+" (log: "+run+'/'+stage.name+".log)");
        (void)get(stage.name+".log");
    }
    require(lines(get("stage-results.tsv"))==stages,"wrong operational stages or observed exit statuses");
    Names actual;
    for(auto& line:lines(report)){
        if(line.starts_with("PASS "))actual.insert(line);
        require(!line.starts_with("FAIL")&&!line.starts_with("BLOCKED")&&(!line.starts_with("Overall:")||line=="Overall: PASSED"),"contradictory operational summary");
    }
    require(actual==declared,"missing, extra or duplicate operational summary stages");
    marker(get("build.log"),"PASS: fresh installed artifacts and exact shared library resolution");
    marker(get("credentials.log"),"Fresh demo credentials provisioned (7-day lifetime, issuer private key not retained).");
    marker(get("credentials.log"),run+"/credentials/client.pem: OK");
    marker(get("credentials.log"),run+"/credentials/server.pem: OK");
    marker(get("unit.log"),"PASS: unit static verification exited 0");
    operational_config(get("configuration-ctest.log"),get("configuration-LastTest.log"),run+"/configuration-LastTest.log");
    auto validate_smoke=[&](const string& name,Names passes,const string& verdict,const string& rejection){
        const auto& log=get(name+".log"); Names seen,failed,finals;
        for(auto& line:lines(log)){
            if(line.starts_with("PASS "))seen.insert(line);
            if(line.starts_with("DEPLOYMENT FAILED:"))failed.insert(line);
            if(line=="TRANSPORT SMOKE PASSED"||line=="FULL DEPLOYMENT SMOKE PASSED")finals.insert(line);
            require(!line.starts_with("FAIL:")&&!line.starts_with("ERROR:"),"contradictory smoke log: "+name);
        }
        require(seen==passes&&failed==(rejection.empty()?Names{}:Names{"DEPLOYMENT FAILED: "+rejection})&&finals==(verdict.empty()?Names{}:Names{verdict}),"wrong actual smoke result: "+name);
    };
    validate_smoke("transport",{transport_marker,process_marker},"TRANSPORT SMOKE PASSED","");
    for(auto& [name,reason]:rejection_reasons)validate_smoke(name,name=="missing-child"?Names{transport_marker}:Names{},"",reason);
    validate_smoke("recovery",{transport_marker,process_marker},"TRANSPORT SMOKE PASSED","");
    validate_smoke("delegated-service",{kernel_marker,transport_marker,process_marker},"FULL DEPLOYMENT SMOKE PASSED","");
    marker(get("delegated-service.log"),"PASS: transient service collected");
    marker(get("delegated-service.log"),"PASS: installed artifacts unchanged");
    Names paths; const std::regex hash(R"(^[a-f0-9]{64}  (.+)$)"); std::smatch m;
    for(auto& line:lines(get("artifacts.sha256"))){require(std::regex_match(line,m,hash),"invalid artifact hash row");paths.insert(m[1]);}
    Names expected_paths; for(auto& path:artifact_files)expected_paths.insert(run+'/'+path);
    require(paths==expected_paths,"wrong installed artifact hash inventory");
    std::cout<<"PASS: operational installed gate (13 smoke checks + 16 configuration cases = 29/29)\n";
}
void operational_dir(const fs::path& run){
    require(fs::is_directory(run),"missing operational report");
    OpsFiles files;
    for(auto& stage:operation_stages)files.emplace(stage.name+".log",read(run/(stage.name+".log")));
    for(auto name:{"summary.txt","stage-results.tsv","configuration-ctest.log","configuration-LastTest.log","artifacts.sha256"})files.emplace(name,read(run/name));
    operational(files,fs::canonical(run).string());
}
// Independent synthetic evidence contracts: never use these as qualification evidence.
string fixture(const Names& names, int repeats=1) {
    std::ostringstream s;
    s << "Test project /fixture\n";
    size_t i=0;
    for (const auto& name:names) {
        ++i;
        for(int r=1;r<repeats;++r) s<<"    Test #"<<i<<": "<<name<<" .... Passed 0.01 sec\n";
        s<<i<<'/'<<names.size()<<" Test #"<<i<<": "<<name<<" .... Passed 0.01 sec\n";
    }
    s<<"100% tests passed, 0 tests failed out of "<<names.size()<<'\n';
    return s.str();
}
void selftest() {
    const string release_markers="Release package/consumer gate PASSED (core)\nRelease package/consumer gate PASSED (process)\nRelease qualification PASSED: production core+process/TLS installs, real consumers, optimized CTest.\n";
    const string coverage_markers="Workers production line coverage: 100.00% (6919/6919; uncovered: 0)\nCoverage gate PASSED\nCoverage missing .gcda audit PASSED: 2 missing objects, zero executable lines\n";
    const string sep="== TSan-instrumented runtime and concurrency contracts ==\n";
    vector<std::pair<string,string>> cases={
        {"release",fixture(current_release)+release_markers},
        {"coverage",fixture(current_coverage)+coverage_markers},
        {"asan",fixture(current_asan)},
        {"tsan",fixture(current_kernel)+sep+fixture(current_tsan)},
        {"stress-2",fixture(current_ordinary)+fixture({"workers_stress"},2)+fixture({"workers_process_lifecycle_stress"},2)},
        {"stress-30-reuse",fixture({"workers_stress"},30)+fixture({"workers_process_lifecycle_stress"},30)}
    };
    size_t count=0;
    auto reject=[&](auto action) {
        bool failed=false;
        try {action();} catch (const std::runtime_error&) {failed=true;}
        require(failed,"synthetic false positive");++count;
    };
    for(auto& [kind,log]:cases) {
        verify(kind,log);++count;
        auto bad=log;bad.replace(bad.find("Passed"),6,"Failed");
        reject([&]{verify(kind,bad);});
    }
    auto missing=current_asan;missing.erase("workers_process_restart_cause_contract");
    reject([&]{verify("asan",fixture(missing));});
    reject([&]{verify("asan",fixture(current_asan)+"ERROR: AddressSanitizer: fixture\n");});
    auto bad=coverage_markers;bad.replace(bad.find("6919/6919"),9,"100/100");
    reject([&]{verify("coverage",fixture(current_coverage)+bad);});
    std::ostringstream details;size_t i=0;
    for(auto& name:asan)details<<++i<<'/'<<asan.size()<<" Testing: "<<name<<"\nTest Passed.\n";
    details<<"End testing:\n";lasttest(details.str(),asan);++count;
    reject([&]{lasttest(details.str()+"WARNING: ThreadSanitizer: fixture\n",asan);});
    bool located=false;
    try { clean("one\ntwo\nERROR: AddressSanitizer: fixture\n", "report.log"); }
    catch(const std::runtime_error& e) { located=string(e.what())=="sanitizer diagnostic: report.log:3: ERROR: AddressSanitizer: fixture"; }
    require(located,"missing diagnostic location");++count;
    const string report="| `src/process/policy_launch.cpp` | 41/41 | 100.00% |\n| `src/process/policy_launcher.cpp` | 59/59 | 100.00% |\n";
    policy(report);++count;
    reject([&]{policy(report+report);});
    std::cout<<"PASS: native evidence contracts ("<<count<<'/'<<count<<")\n";
    count=0;
    auto missing_body=current_kernel; missing_body.erase("workers_process_body");
    reject([&]{verify("tsan",fixture(missing_body)+sep+fixture(current_tsan));});
    auto missing_guard=current_tsan; missing_guard.erase("workers_process_body_guard");
    reject([&]{verify("tsan",fixture(current_kernel)+sep+fixture(missing_guard));});
    auto wrong_phase=current_tsan; wrong_phase.insert("workers_process_body");
    reject([&]{verify("tsan",fixture(current_kernel)+sep+fixture(wrong_phase));});
    reject([&]{verify("tsan",fixture(kernel)+sep+fixture(tsan));});
    verify("historical-tsan",fixture(kernel)+sep+fixture(tsan)); ++count;
    verify("historical-asan",fixture(asan)); ++count;
    std::cout<<"PASS: U14 phase inventory controls ("<<count<<'/'<<count<<")\n";
    count=0;
    const string mqtt_markers="PASS: installed MQTT factory API and six exact library symbols\nPASS: installed MQTT plain binary and empty payload delivery; stop verified\nPASS: installed MQTT tls binary and empty payload delivery; stop verified\n";
    auto last_fixture=[](const Names& ns){std::ostringstream s;size_t i=0;for(auto& n:ns)s<<++i<<'/'<<ns.size()<<" Testing: "<<n<<"\nTest Passed.\n";s<<"End testing:\n";return s.str();};
    size_t off_total=0,on_total=0;
    for(auto base:{"core","process","tls","combined"}){
        auto off=installed_inventory(base);auto on=installed_inventory(string(base)+"-mqtt");
        off_total+=off.size();on_total+=on.size();
        installed(base,fixture(off),last_fixture(off),"<fixture>");++count;
        installed(string(base)+"-mqtt",fixture(on),last_fixture(on)+mqtt_markers,"<fixture>");++count;
        reject([&]{installed(string(base)+"-mqtt",fixture(off),last_fixture(off)+mqtt_markers,"<fixture>");});
        reject([&]{installed(string(base)+"-mqtt",fixture(on),last_fixture(on),"<fixture>");});
        auto missing=on;missing.erase("mqtt_installed_tls");
        reject([&]{installed(string(base)+"-mqtt",fixture(missing),last_fixture(missing)+mqtt_markers,"<fixture>");});
    }
    require(off_total==45&&on_total==56,"installed matrix count regression");++count;
    std::cout<<"PASS: MQTT installed evidence controls ("<<count<<'/'<<count<<"; synthetic only)\n";
    count=0;
    for(auto mode:{"core","combined"}){
        auto groups=lifecycle_inventory(mode); Names names; for(auto& [name,markers]:groups)names.insert(name);
        std::ostringstream detail; size_t i=0;
        for(auto& [name,markers]:groups){detail<<++i<<'/'<<names.size()<<" Testing: "<<name<<'\n';for(auto& marker:markers)detail<<"PASS: "<<marker<<'\n';detail<<"Test Passed.\n";}
        detail<<"End testing:\n"; const auto good=detail.str(); const auto log=fixture(names);
        lifecycle(mode,log,good,"<fixture>");++count;
        auto bad=good; auto at=bad.find("PASS: "); bad.erase(at,bad.find('\n',at)-at+1);
        reject([&]{lifecycle(mode,log,bad,"<fixture>");});
        bad=good; at=bad.find("PASS: "); bad.insert(at,bad.substr(at,bad.find('\n',at)-at+1));
        reject([&]{lifecycle(mode,log,bad,"<fixture>");});
        reject([&]{lifecycle(mode,log,good+"ERROR: AddressSanitizer\n","<fixture>");});
        reject([&]{lifecycle(mode,log,good+"FAIL: explicit contradiction\n","<fixture>");});
        auto missing=names; missing.erase(missing.begin());
        reject([&]{lifecycle(mode,fixture(missing),good,"<fixture>");});
    }
    require(lifecycle_inventory("core").size()==4&&lifecycle_inventory("combined").size()==26,"lifecycle CTest inventory regression");++count;
    std::cout<<"PASS: installed lifecycle evidence controls ("<<count<<'/'<<count<<"; synthetic only)\n";
    count=0;
    const string op_run="/fixture/run"; OpsFiles op;
    op["summary.txt"]="Run: "+op_run+"\n";
    op["stage-results.tsv"]="stage\tcontract\tobserved_exit\n";
    for(auto& stage:operation_stages){op["summary.txt"]+="PASS "+stage.label+" (log: "+op_run+"/"+stage.name+".log)\n";op["stage-results.tsv"]+=stage.name+'\t'+stage.label+'\t'+std::to_string(stage.rc)+'\n';op[stage.name+".log"]="";}
    op["summary.txt"]+="Overall: PASSED\n";
    op["build.log"]="PASS: fresh installed artifacts and exact shared library resolution\n";
    op["credentials.log"]=op_run+"/credentials/client.pem: OK\n"+op_run+"/credentials/server.pem: OK\nFresh demo credentials provisioned (7-day lifetime, issuer private key not retained).\n";
    op["unit.log"]="PASS: unit static verification exited 0\n";
    op["configuration-ctest.log"]=fixture({"workers_security_config_contract"});
    op["configuration-LastTest.log"]="1/1 Testing: workers_security_config_contract\n";
    for(auto& name:config_cases)op["configuration-LastTest.log"]+="PASS "+name+'\n';
    op["configuration-LastTest.log"]+="SUMMARY: 16 PASS, 0 FAIL (16 required)\nTest Passed.\nEnd testing:\n";
    op["transport.log"]=op["recovery.log"]=transport_marker+'\n'+process_marker+"\nTRANSPORT SMOKE PASSED\n";
    for(auto& [name,reason]:rejection_reasons)op[name+".log"]=(name=="missing-child"?transport_marker+'\n':string{})+"DEPLOYMENT FAILED: "+reason+'\n';
    op["delegated-service.log"]=kernel_marker+'\n'+transport_marker+'\n'+process_marker+"\nFULL DEPLOYMENT SMOKE PASSED\nPASS: transient service collected\nPASS: installed artifacts unchanged\n";
    for(auto& name:artifact_files)op["artifacts.sha256"]+=string(64,'a')+"  "+op_run+'/'+name+'\n';
    operational(op,op_run);++count;
    for(auto name:{"summary.txt","stage-results.tsv","configuration-LastTest.log","transport.log","wrong-peer.log","delegated-service.log","artifacts.sha256"}){
        auto bad=op;bad[name].clear();reject([&]{operational(bad,op_run);});
    }
    auto wrong=op;auto at=wrong["stage-results.tsv"].find("wrong-peer\t");at=wrong["stage-results.tsv"].find("\t1\n",at);wrong["stage-results.tsv"].replace(at,3,"\t124\n");reject([&]{operational(wrong,op_run);});
    wrong=op;wrong["revoked.log"]+="TRANSPORT SMOKE PASSED\n";reject([&]{operational(wrong,op_run);});
    wrong=op;wrong["configuration-LastTest.log"]+="PASS tls-key\n";reject([&]{operational(wrong,op_run);});
    wrong=op;at=wrong["delegated-service.log"].find("PASS: transient service collected\n");wrong["delegated-service.log"].erase(at,string("PASS: transient service collected\n").size());reject([&]{operational(wrong,op_run);});
    wrong=op;wrong["summary.txt"]+="Overall: PASSED\n";reject([&]{operational(wrong,op_run);});
    std::cout<<"PASS: operational evidence controls ("<<count<<'/'<<count<<"; synthetic only)\n";
    count=0;
    auto color=[](const string& text){string result;for(auto& line:lines(text))result+="\x1b[0m"+line+"\x1b[0m\n";return result;};
    const auto colored_ctest=color(op.at("configuration-ctest.log"));
    const auto colored_last=color(op.at("configuration-LastTest.log"));
    operational_config(colored_ctest,colored_last,"<colored fixture>");++count;
    auto colored=op;colored["configuration-ctest.log"]=colored_ctest;colored["configuration-LastTest.log"]=colored_last;
    operational(colored,op_run);++count;
    reject([&]{operational_config(colored_ctest,colored_last+"\x1b[0mPASS tls-key\x1b[0m\n","<duplicate>");});
    reject([&]{operational_config(colored_ctest,colored_last+"\x1b[31mFAIL tls-key\x1b[0m\n","<failure>");});
    reject([&]{operational_config(colored_ctest,colored_last+"\x1b[2J","<unsupported control>");});
    reject([&]{operational_config(colored_ctest,colored_last+"ERROR: Address\x1b[31mSanitizer\x1b[0m\n","<diagnostic>");});
    auto missing_colored=colored_last;auto pos=missing_colored.find("\x1b[0mPASS tls-key\x1b[0m\n");require(pos!=string::npos,"bad color control fixture");missing_colored.erase(pos,string("\x1b[0mPASS tls-key\x1b[0m\n").size());
    reject([&]{operational_config(colored_ctest,missing_colored,"<missing case>");});
    std::cout<<"PASS: operational ANSI evidence controls ("<<count<<'/'<<count<<"; synthetic only)\n";



}
int main(int argc,char** argv){try{if(argc==2&&string(argv[1])=="--selftest"){selftest();return 0;}require(argc>=3,"usage: evidence <gate> <log> | --lasttest <gate> <log> | --focused <gate> <dir> | --headers <baseline> <candidate>");string mode=argv[1];if(mode=="--installed"){require(argc==5,"wrong arguments");installed(argv[2],read(argv[3]),read(argv[4]),argv[4]);}else if(mode=="--operational-config"){require(argc==4,"wrong arguments");operational_config(read(argv[2]),read(argv[3]),argv[3]);}else if(mode=="--operational"){require(argc==3,"wrong arguments");operational_dir(argv[2]);}else if(mode=="--lifecycle"){require(argc==5,"wrong arguments");lifecycle(argv[2],read(argv[3]),read(argv[4]),argv[4]);}else if(mode=="--lasttest"){require(argc==4,"wrong arguments");const std::map<string,Names> sets={{"asan",current_asan},{"tsan",current_tsan},{"kernel",current_kernel},{"historical-asan",asan},{"historical-tsan",tsan},{"historical-kernel",kernel}};lasttest(read(argv[3]),sets.at(argv[2]),argv[3]);}else if(mode=="--focused"){require(argc==4,"wrong arguments");focused(argv[2],argv[3]);}else if(mode=="--headers"){require(argc==4,"wrong arguments");headers(argv[2],argv[3]);}else{require(argc==3,"wrong arguments");if(mode=="--policy-coverage")policy(read(argv[2]));else verify(mode,read(argv[2]),argv[2]);}return 0;}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
