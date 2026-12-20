#include <Workers/runtime/native_cgroup_owner_launch.hpp>
#include "fixture_client.hpp"
#include <array>
#include <atomic>
#include <cerrno>
#include <iostream>
#include <thread>
using namespace Workers::runtime;
struct Fake final : OwnerLaunchAdapter {
  explicit Fake(OwnerLaunchResult r) : result(r) {}
  OwnerLaunchResult result;
  std::atomic<int> calls{0};
  OwnerLaunchResult request_launch() noexcept override { ++calls; return result; }
};
// Exercise the private wire in-process, without a cgroup or policy change.
bool wire_case(std::string_view reply, OwnerLaunchStatus expected) {
  int fd[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fd) != 0) return false;
  bool request_ok = false;
  std::thread owner([&] {
    char c{};
    for (char want : owner_fixture::request) {
      if (::recv(fd[1], &c, 1, 0) != 1 || c != want) { ::close(fd[1]); return; }
    }
    request_ok = true;
    for (char byte : reply) {
      if (::send(fd[1], &byte, 1, MSG_NOSIGNAL) != 1) break;
    }
    ::close(fd[1]);
  });
  OwnerLaunchResult r;
  { owner_fixture::Adapter adapter(fd[0]); NativeCgroupOwnerLaunch session(adapter); r = session.launch(); }
  owner.join();
  return request_ok && r.status == expected && r.error == (expected == OwnerLaunchStatus::completed ? 0 : EPROTO);
}
int main() {
  const std::array<OwnerLaunchResult, 8> values{{
    {OwnerLaunchStatus::completed, 0}, {OwnerLaunchStatus::denied, EPERM},
    {OwnerLaunchStatus::failed, EIO}, {OwnerLaunchStatus::indeterminate, ETIMEDOUT},
    {OwnerLaunchStatus::completed, EIO}, {OwnerLaunchStatus::failed, 0},
    {OwnerLaunchStatus::denied, -1}, {static_cast<OwnerLaunchStatus>(99), 1}}};
  for (std::size_t i = 0; i < values.size(); ++i) {
    Fake fake(values[i]); NativeCgroupOwnerLaunch launch(fake);
    auto r = launch.launch();
    auto expected = i < 4 ? values[i] : OwnerLaunchResult{OwnerLaunchStatus::indeterminate, EPROTO};
    if (r.status != expected.status || r.error != expected.error || fake.calls != 1) return 1;
    r = launch.launch();
    if (r.status != OwnerLaunchStatus::denied || r.error != EALREADY || fake.calls != 1) return 2;
  }
  Fake fake({OwnerLaunchStatus::completed,0}); NativeCgroupOwnerLaunch launch(fake);
  OwnerLaunchResult a{}, b{};
  std::thread t([&]{ a=launch.launch(); }); b=launch.launch(); t.join();
  if (fake.calls != 1 || (a.status==OwnerLaunchStatus::completed)==(b.status==OwnerLaunchStatus::completed)) return 3;
  if ((a.status==OwnerLaunchStatus::completed ? b : a).error != EALREADY) return 4;
  if (owner_fixture::fixture_fd("3") != 3 || owner_fixture::fixture_fd("2") != -1 || owner_fixture::fixture_fd("3junk") != -1 || owner_fixture::fixture_fd(nullptr) != -1) return 5;
  if (!wire_case(owner_fixture::success, OwnerLaunchStatus::completed) ||
      !wire_case("wrong\n", OwnerLaunchStatus::indeterminate) ||
      !wire_case("", OwnerLaunchStatus::indeterminate) ||
      !wire_case(owner_fixture::success.substr(0, 3), OwnerLaunchStatus::indeterminate)) return 6;
  { owner_fixture::Adapter adapter(-1); NativeCgroupOwnerLaunch session(adapter);
    const auto r = session.launch(); if (r.status != OwnerLaunchStatus::denied || r.error != EINVAL) return 7; }
  std::cout << "PASS: private fixture wire success, malformed, EOF, short reply and invalid descriptor (5/5)\n";
  std::cout << "PASS: owner-launch API result validation and one-shot concurrency (9/9); fixture descriptor parsing (4/4)\n";
}
