// Test consumer only. The test owner establishes the private connected channel.
#include <Workers/runtime/native_cgroup_owner_socket.hpp>
#include <charconv>
#include <chrono>
#include <iostream>
#include <string_view>
using namespace Workers::runtime;
template<class T> bool parse(const char* s, T& out) {
  const std::string_view text(s);
  const auto r=std::from_chars(text.data(),text.data()+text.size(),out);
  return r.ec==std::errc{} && r.ptr==text.data()+text.size();
}
int main(int argc,char** argv) {
  int fd=-1; OwnerSocketPeer peer{};
  if(argc!=5 || !parse(argv[1],fd) || fd<3 || !parse(argv[2],peer.pid) ||
      !parse(argv[3],peer.uid) || !parse(argv[4],peer.gid)) return 2;
  NativeCgroupOwnerSocket adapter(fd,peer,std::chrono::seconds(30));
  NativeCgroupOwnerLaunch session(adapter);
  const auto result=session.launch();
  if(result.status!=OwnerLaunchStatus::completed || result.error!=0) {
    std::cerr<<"owner result="<<static_cast<int>(result.status)<<" errno="<<result.error<<'\n';
    return 1;
  }
  std::cout<<"OWNER-LAUNCH-COMPLETED\n";
  return 0;
}
