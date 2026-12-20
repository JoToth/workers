#include "../../src/process/body_start_gate.hpp"
#include <cstdlib>
#include <iostream>
#include <sys/wait.h>
#include <vector>
#if defined(WORKERS_BODY_GATE_GCOV)
extern "C" void __gcov_dump();
#endif
using Workers::process::detail::BodyStartGate;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
static void scenario(bool release) {
    BodyStartGate gate;
    CHECK(gate.prepare(4));
    std::vector<pid_t> children;
    for (int i=0;i<4;++i) {
        const auto pid=::fork(); CHECK(pid>=0);
        if (pid==0) {
            const int result=gate.await_release() ? 0 : 7;
#if defined(WORKERS_BODY_GATE_GCOV)
            __gcov_dump();
#endif
            ::_exit(result);
        }
        children.push_back(pid);
    }
    for (auto pid:children) { int status; CHECK(::waitpid(pid,&status,WNOHANG)==0); }
    if (release) CHECK(gate.release()); else gate.cancel();
    for (auto pid:children) {
        int status; CHECK(::waitpid(pid,&status,0)==pid);
        CHECK(WIFEXITED(status)); CHECK(WEXITSTATUS(status)==(release?0:7));
    }
}
int main() {
    BodyStartGate invalid; CHECK(!invalid.prepare(0)); CHECK(!invalid.prepare(PIPE_BUF+1)); CHECK(!invalid.release());
    BodyStartGate duplicate; CHECK(duplicate.prepare(1)); CHECK(!duplicate.prepare(1));
    duplicate.cancel(); CHECK(!duplicate.release()); CHECK(!duplicate.await_release());
    scenario(true); scenario(false);
}
