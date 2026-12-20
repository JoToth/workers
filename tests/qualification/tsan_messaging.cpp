// Catch2 case isolation for TSan. Only the test driver uses libxml2.
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
namespace fs=std::filesystem;
using std::string;using Args=std::vector<string>;using Names=std::set<string>;
void require(bool ok,const string& msg){if(!ok)throw std::runtime_error(msg);}
using Doc=std::unique_ptr<xmlDoc,decltype(&xmlFreeDoc)>;
Doc parse(const string& raw){require(raw.size()<=64*1024*1024,"oversized XML");Doc d(xmlReadMemory(raw.data(),static_cast<int>(raw.size()),"case.xml",nullptr,XML_PARSE_NONET|XML_PARSE_NOERROR|XML_PARSE_NOWARNING),xmlFreeDoc);require(d&&!d->intSubset&&!d->extSubset,"invalid or unsupported XML");return d;}
string attr(xmlNode* node,const char* key){auto p=xmlGetProp(node,BAD_CAST key);require(p!=nullptr,string("missing XML attribute ")+key);string s(reinterpret_cast<char*>(p));xmlFree(p);return s;}
bool named(xmlNode* node,const char* name){return node&&node->type==XML_ELEMENT_NODE&&xmlStrEqual(node->name,BAD_CAST name);}
std::vector<xmlNode*> children(xmlNode* node,const char* name){std::vector<xmlNode*> result;for(auto p=node->children;p;p=p->next)if(named(p,name))result.push_back(p);return result;}
string content(xmlNode* node){auto p=xmlNodeGetContent(node);require(p!=nullptr,"missing XML text");string s(reinterpret_cast<char*>(p));xmlFree(p);return s;}
string read(const fs::path& p){std::ifstream in(p,std::ios::binary);require(bool(in),"missing report: "+p.string());std::ostringstream s;s<<in.rdbuf();require(!in.bad(),"read error");return s.str();}
struct Result{int rc;string output,xml;};
using Invoke=std::function<Result(const Args&)>;
void run_cases(const Invoke& invoke,int expected,int tls_count,std::ostream& out){
    require(tls_count>0&&tls_count<expected,"invalid expected counts");
    auto call=[&](const Args& args){auto result=invoke(args);if(!result.output.empty())out<<result.output<<std::flush;require(result.rc==0,"Catch2 failed (exit "+std::to_string(result.rc)+")");require(result.output.find("ThreadSanitizer:")==string::npos&&result.xml.find("ThreadSanitizer:")==string::npos,"TSan diagnostic");return parse(result.xml);};
    auto inventory=[&](Args args,int count){args.push_back("--list-tests");auto d=call(args);auto root=xmlDocGetRootElement(d.get());require(named(root,"MatchingTests"),"unexpected inventory root");Names names;for(auto c:children(root,"TestCase")){auto n=children(c,"Name");require(n.size()==1,"wrong test name inventory");auto name=content(n[0]);require(!name.empty()&&names.insert(name).second,"duplicate or empty case name");}require(names.size()==static_cast<size_t>(count),"wrong test inventory size");return names;};
    auto names=inventory({},expected),tls=inventory({"[tls]"},tls_count),non=inventory({"~[tls]"},expected-tls_count);Names joined=tls;for(auto& n:non)require(joined.insert(n).second,"overlapping inventories");require(joined==names,"inventories do not partition suite");Names seen;
    auto account=[&](const Args& args,const Names& allowed,int count){auto d=call(args);auto root=xmlDocGetRootElement(d.get());require(named(root,"Catch2TestRun"),"unexpected case report root");auto cases=children(root,"TestCase"),totals=children(root,"OverallResultsCases");require(cases.size()==static_cast<size_t>(count)&&totals.size()==1,"wrong case count");auto t=totals[0];require(attr(t,"successes")==std::to_string(count)&&attr(t,"failures")=="0"&&attr(t,"expectedFailures")=="0"&&attr(t,"skips")=="0","failed or skipped case");for(auto c:cases){auto n=attr(c,"name");require(allowed.contains(n)&&seen.insert(n).second,"unexpected or repeated case");out<<"PASS "<<n<<'\n';}};
    int independent=expected-tls_count;
    out<<"TSan messaging: "<<expected<<" cases ("<<independent<<" independent, "<<tls_count<<" TLS in one process)\n";
    for(int i=0;i<independent;++i){out<<"TSan non-TLS messaging shard "<<i+1<<'/'<<independent<<'\n';account({"~[tls]","--shard-count",std::to_string(independent),"--shard-index",std::to_string(i)},non,1);}
    require(seen==non,"not all non-TLS cases ran");out<<"TSan complete TLS group ("<<tls_count<<" cases, original process grouping)\n";account({"[tls]"},tls,tls_count);require(seen==names,"not all discovered cases ran");out<<"TSan messaging PASS: "<<seen.size()<<'/'<<expected<<" instrumented cases, no skips\n";
}
struct Scratch{fs::path p;Scratch(){auto name=(fs::temp_directory_path()/"workers-tsan-cases-XXXXXX").string();std::vector<char> v(name.begin(),name.end());v.push_back(0);require(mkdtemp(v.data())!=nullptr,"mkdtemp");p=v.data();}~Scratch(){std::error_code e;fs::remove_all(p,e);}};
Result execute(const fs::path& executable,const fs::path& dir,const Args& args){
    auto xml=dir/"case.xml",out=dir/"stdout.log";fs::remove(xml);
    Args all={"timeout","--kill-after=5s","60s",executable.string(),"--reporter","xml","--order","decl","--rng-seed","12345"};all.insert(all.end(),args.begin(),args.end());all.insert(all.end(),{"--out",xml.string()});std::vector<char*> argv;for(auto& a:all)argv.push_back(a.data());argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;require(posix_spawn_file_actions_init(&actions)==0,"spawn actions init");int rc=posix_spawn_file_actions_addopen(&actions,STDOUT_FILENO,out.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0600);if(!rc)rc=posix_spawn_file_actions_adddup2(&actions,STDOUT_FILENO,STDERR_FILENO);pid_t pid=-1;if(!rc)rc=posix_spawnp(&pid,argv[0],&actions,nullptr,argv.data(),environ);posix_spawn_file_actions_destroy(&actions);require(rc==0,"spawn child failed");int status;pid_t done;do{done=waitpid(pid,&status,0);}while(done<0&&errno==EINTR);require(done==pid,"waitpid failed");int exit=WIFEXITED(status)?WEXITSTATUS(status):128;auto output=read(out);auto raw=fs::is_regular_file(xml)?read(xml):string{};if(exit&&!raw.empty())output+=raw;return {exit,output,raw};
}
void selftest(){
    const Args faults={"short-list","duplicate-list","overlap","repeated","empty","extra","skip","exit","warning-stdout","warning-xml","missing","malformed","timeout","short-tls","repeated-tls","wrong-tls","skip-tls","exit-tls","warning-tls"};
    auto mock=[&](const string& fault){int calls=0;std::ostringstream synthetic_output;run_cases([&](const Args& args){++calls;auto has=[&](const string& s){return std::find(args.begin(),args.end(),s)!=args.end();};bool list=has("--list-tests"),tls=has("[tls]"),non=has("~[tls]");Args selected=tls?Args{"TLS case one","TLS case two"}:non?Args{"case one","case &amp; two"}:Args{"case one","case &amp; two","TLS case one","TLS case two"};string xml;if(list){if(fault=="short-list")selected.pop_back();if(fault=="duplicate-list")selected.back()=selected.front();if(fault=="overlap"&&tls)selected[0]="case one";xml="<MatchingTests>";for(auto& n:selected)xml+="<TestCase><Name>"+n+"</Name></TestCase>";xml+="</MatchingTests>";}else{if(non){auto i=std::find(args.begin(),args.end(),"--shard-index");require(i!=args.end()&&i+1!=args.end()&&has("--shard-count")&&has("2"),"wrong shard arguments");selected={selected.at(fault=="repeated"?0:std::stoi(*(i+1)))};}else{require(tls&&!has("--shard-count")&&!has("--shard-index"),"TLS group must be one process");if(fault=="short-tls")selected.pop_back();if(fault=="repeated-tls")selected[1]=selected[0];if(fault=="wrong-tls")selected[0]="case one";}xml="<Catch2TestRun>";if(fault!="empty")for(auto& n:selected)xml+="<TestCase name=\""+n+"\"/>";if(fault=="extra")xml+="<TestCase name=\"extra\"/>";xml+="<OverallResultsCases successes=\""+std::to_string(selected.size())+"\" failures=\"0\" expectedFailures=\"0\" skips=\""+((fault=="skip"||(fault=="skip-tls"&&tls))?"1":"0")+"\"/>";if(fault=="warning-xml"||(fault=="warning-tls"&&tls))xml+="<StdErr>WARNING: ThreadSanitizer:</StdErr>";xml+="</Catch2TestRun>";if(fault=="missing")xml.clear();if(fault=="malformed")xml="<invalid";if(fault=="timeout")return Result{124,"",xml};}return Result{(!list&&((fault=="exit"&&non)||(fault=="exit-tls"&&tls)))?66:0,fault=="warning-stdout"?"WARNING: ThreadSanitizer:\n":"",xml};},4,2,synthetic_output);require(calls==6,"wrong mock invocation count");};
    mock("");for(auto& fault:faults){bool rejected=false;try{mock(fault);}catch(const std::runtime_error&){rejected=true;}require(rejected,"mock fault accepted: "+fault);}std::cout<<"PASS: TSan case runner contracts (20/20)\n";
}
int main(int argc,char** argv){try{if(argc==2&&string(argv[1])=="--selftest")selftest();else{require(argc==4,"usage: workers_tsan_messaging EXE TOTAL TLS");auto exe=fs::canonical(argv[1]);Scratch scratch;run_cases([&](const Args& args){return execute(exe,scratch.p,args);},std::stoi(argv[2]),std::stoi(argv[3]),std::cout);}return 0;}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
