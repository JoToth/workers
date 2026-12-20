#!/usr/bin/env bash
# Real TCP listener and dummy client: orchestration only, NOT MQTT evidence.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
cxx=${1:-c++}
"$cxx" -std=c++20 -Wall -Wextra -Werror "$root/tests/execution/mqtt_broker_socket.cpp" -o "$tmp/probe"
cat > "$tmp/listener.cpp" <<'CPP'
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fstream>
#include <iostream>
#include <string>
int main(int argc, char** argv) {
    if (argc != 3 || std::string(argv[1]) != "-c") return 2;
    std::ifstream config(argv[2]); std::string listener, host; unsigned port;
    if (!(config >> listener >> port >> host) || listener != "listener" || host != "127.0.0.1") return 2;
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one))) return 3;
    sockaddr_in address{}; address.sin_family=AF_INET; address.sin_port=htons(port); address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(fd, 8)) return 4;
    std::cout << "fixture-pid " << getpid() << std::endl;
    while (true) { int client=accept(fd,nullptr,nullptr); if (client < 0) return 5; close(client); }
}
CPP
"$cxx" -std=c++20 -Wall -Wextra -Werror "$tmp/listener.cpp" -o "$tmp/listener"
cat > "$tmp/client" <<'CLIENT'
#!/usr/bin/env bash
set -euo pipefail
[[ $1 == mqtt://127.0.0.1:* && $2 == plain && -z ${WORKERS_TEST_MQTT_THREADED_PARENT:-} ]]
printf 'fixture-dir %s\n' "$3"
case ${FIXTURE_CLIENT:-restart} in
  fail) exit 42;;
  skip) exit 77;;
  restart) touch "$3/restart"; for ((i=0;i<100;i++)); do [[ ! -e $3/restarted ]] || exit 0; sleep .05; done; exit 1;;
esac
CLIENT
chmod +x "$tmp/client"
harness="$root/tests/execution/mqtt_broker.sh"
check(){ local expected=$1; shift; local rc=0; bash "$harness" "$tmp/probe" "$tmp/client" "$@" > "$tmp/log" 2>&1 || rc=$?; [[ $rc == "$expected" ]] || { cat "$tmp/log"; echo "expected $expected, got $rc"; return 1; }; }
cleaned(){ local pid path; while read -r _ pid; do ! kill -0 "$pid" 2>/dev/null || return 1; done < <(grep '^fixture-pid ' "$tmp/log"); while read -r _ path; do [[ ! -e $path ]] || return 1; done < <(grep '^fixture-dir ' "$tmp/log"); }
WORKERS_TEST_MQTT_THREADED_PARENT=ignored check 0 "$tmp/listener" plain
[[ $(grep -c '^fixture-pid ' "$tmp/log") == 2 ]]; cleaned
FIXTURE_CLIENT=fail check 1 "$tmp/listener" plain; grep -q 'client test failed: 42' "$tmp/log"; cleaned
FIXTURE_CLIENT=skip check 1 "$tmp/listener" plain; grep -q 'client test failed: 77' "$tmp/log"; cleaned
check 77 "$tmp/missing" plain; grep -q 'broker executable missing' "$tmp/log"
unset WORKERS_TEST_MQTT_THREADED_PARENT
check 77 "$tmp/listener" cgroup; grep -q 'requires delegated' "$tmp/log"
check 1 /bin/false plain; grep -q 'broker exited before ready' "$tmp/log"
echo 'PASS: MQTT harness orchestration contracts (6/6, TCP fixture only; no MQTT broker evidence)'
