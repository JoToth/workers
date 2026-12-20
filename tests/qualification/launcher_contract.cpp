// Native test driver for the trusted, local policy launcher. Not installed.
#include <array>
#include <algorithm>
#include <cstdlib>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Bytes = std::vector<unsigned char>;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct Session {
    int a = -1, b = -1;
    pid_t pid = -1;
    ~Session() {
        if (a >= 0) close(a);
        if (b >= 0) close(b);
        if (pid > 0) {
            kill(pid, SIGKILL);
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        }
    }
};
void append(Bytes& out, std::uint64_t n, unsigned count) {
    for (unsigned i = 0; i < count; ++i) out.push_back((n >> (8*i)) & 255);
}
Bytes frame(unsigned kind, unsigned size, std::uint64_t id) {
    Bytes out;
    append(out, 1, 2); append(out, kind, 2); append(out, size, 4); append(out, id, 8);
    return out;
}
Bytes encode(const std::vector<std::string>& values) {
    Bytes out;
    for (auto& value : values) { out.insert(out.end(), value.begin(), value.end()); out.push_back(0); }
    return out;
}
void observe(const std::string& launcher, const Bytes& payload, unsigned kind, std::uint64_t id,
             unsigned size, bool extra, const Bytes& expected, int expected_exit) {
    Session s;
    int pair[2];
    require(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0, "socketpair");
    s.a = pair[0]; s.b = pair[1];
    // Avoid the fd=3 CLOEXEC corner case by duplicating the child endpoint first.
    if (s.b == 3) {
        auto moved = fcntl(s.b, F_DUPFD_CLOEXEC, 4);
        require(moved >= 0, "duplicate child endpoint"); close(s.b); s.b = moved;
    }
    posix_spawn_file_actions_t actions;
    require(posix_spawn_file_actions_init(&actions) == 0, "spawn actions init");
    int rc = posix_spawn_file_actions_adddup2(&actions, s.b, 3);
    if (!rc && s.a != 3) rc = posix_spawn_file_actions_addclose(&actions, s.a);
    if (!rc) rc = posix_spawn_file_actions_addclose(&actions, s.b);
    std::array<char*, 3> argv{const_cast<char*>(launcher.c_str()), extra ? const_cast<char*>("unexpected") : nullptr, nullptr};
    char* env[] = {nullptr};
    if (!rc) rc = posix_spawn(&s.pid, launcher.c_str(), &actions, nullptr, argv.data(), env);
    posix_spawn_file_actions_destroy(&actions);
    require(rc == 0, "launcher spawn");
    close(s.b); s.b = -1;
    timeval timeout{4, 0};
    require(setsockopt(s.a, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0, "receive timeout");
    require(setsockopt(s.a, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0, "send timeout");
    auto message = frame(kind, size, id); message.insert(message.end(), payload.begin(), payload.end());
    for (size_t i = 0; i < message.size();) {
        auto n = send(s.a, message.data()+i, message.size()-i, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && extra && errno == EPIPE) break;
        require(n > 0, "launcher send"); i += static_cast<size_t>(n);
    }
    Bytes response;
    // Read through EOF for the fault cases; malformed input needs only its fixed reply.
    while (response.size() < (expected_exit == 1 ? expected.size() : 65)) {
        std::array<unsigned char, 65> buf{};
        auto n = recv(s.a, buf.data(), std::min(buf.size(), (expected_exit == 1 ? expected.size() : 65) - response.size()), 0);
        if (n < 0 && errno == EINTR) continue;
        require(n >= 0, "launcher receive"); if (!n) break;
        response.insert(response.end(), buf.begin(), buf.begin()+n);
    }
    auto deadline = std::chrono::steady_clock::now() + 4s;
    while (std::chrono::steady_clock::now() < deadline) {
        int status = 0; auto done = waitpid(s.pid, &status, WNOHANG);
        if (done == s.pid) {
            s.pid = -1;
            require(response == expected && WIFEXITED(status) && WEXITSTATUS(status) == expected_exit,
                    "unexpected launcher response or exit");
            return;
        }
        require(done == 0 || (done < 0 && errno == EINTR), "waitpid");
        std::this_thread::sleep_for(10ms);
    }
    throw std::runtime_error("launcher failed to exit");
}
void malformed(const std::string& launcher) {
    const std::vector<std::string> valid{"workers-policy-v1","-","-","-","-","0","1","0","/bin/true"};
    unsigned count = 0;
    auto expected = frame(3, 1, 0); expected.push_back(1);
    auto check = [&](Bytes payload, unsigned kind=2, std::uint64_t id=0, unsigned size=0, bool extra=false) {
        ++count;
        try { observe(launcher, payload, kind, id, size ? size : payload.size(), extra, expected, 1); }
        catch (const std::exception& e) { throw std::runtime_error("case " + std::to_string(count) + ": " + e.what()); }
    };
    auto mutate = [&](size_t i, const std::string& value){ auto v=valid; v[i]=value; check(encode(v)); };
    check(encode(valid),3); check(encode(valid),2,9); check({});
    auto truncated=encode(valid); truncated.pop_back(); check(truncated);
    mutate(0,"wrong"); auto short_config=valid; short_config.pop_back(); check(encode(short_config));
    for(auto n:{"not-a-number","064","3","18446744073709551615"}) mutate(1,n);
    mutate(5,"2"); mutate(6,"2"); mutate(6,"0"); mutate(8,"relative");
    for(auto entry:{"not-an-env-entry","=value"}) {auto v=valid;v[7]="1";v.push_back(entry);check(encode(v));}
    check(Bytes(1033,0)); check({},2,0,65537); check({},2,0,0,true);
    require(count==19,"wrong test inventory");
    std::cout << "PASS: exact malformed launcher configuration evidence (19/19 cases)\n";
}
void failures(const std::string& launcher,const std::string& fixture) {
    auto pattern=(fs::temp_directory_path()/"workers-launcher-XXXXXX").string();
    std::vector<char> dir(pattern.begin(),pattern.end());dir.push_back(0);
    require(mkdtemp(dir.data()) != nullptr,"mkdtemp");
    struct Cleanup {fs::path p;~Cleanup(){std::error_code e;fs::remove_all(p,e);}} cleanup{dir.data()};
    auto payload=[](const std::string& target){return encode({"workers-policy-v1","-","-","-","-","0","1","0",target});};
    auto a=payload((cleanup.p/"absent").string());observe(launcher,a,2,0,a.size(),false,frame(3,0,0),3);
    auto b=payload("/bin/true");observe(fixture,b,2,0,b.size(),false,{},4);
    std::cout<<"PASS: actual exec failure and injected parser allocation failure\n";
}
int main(int argc,char** argv) {
    try {
        require(argc==2 || argc==3,"usage: workers_launcher_contract LAUNCHER [FAULT_FIXTURE]");
        if(argc==2) malformed(fs::absolute(argv[1]));
        else failures(fs::absolute(argv[1]),fs::absolute(argv[2]));
        return 0;
    } catch(const std::exception& e) {std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
