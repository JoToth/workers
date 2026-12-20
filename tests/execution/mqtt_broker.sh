#!/usr/bin/env bash
# Private loopback broker, no system service or configuration changes.
set -euo pipefail
[[ $# == 4 ]] || { echo 'Usage: mqtt_broker.sh SOCKET_HELPER CLIENT BROKER MODE' >&2; exit 2; }
probe=$1 client=$2 broker=$3 mode=$4
case "$mode" in plain|tls|bad-host|bad-auth|cgroup) ;; *) exit 2;; esac
skip(){ echo "UNQUALIFIED: $*"; exit 77; }
command -v "$broker" >/dev/null || skip 'mosquitto broker executable missing'
[[ $mode != cgroup || -n ${WORKERS_TEST_MQTT_THREADED_PARENT:-} ]] || skip 'requires delegated threaded cpuset parent'
tls=0
case "$mode" in tls|bad-host|bad-auth) tls=1;; esac
if (( tls )); then
    command -v openssl >/dev/null && command -v mosquitto_passwd >/dev/null || skip 'openssl or mosquitto_passwd missing'
fi
root=$(mktemp -d /tmp/workers-mqtt-XXXXXXXX)
server_pid= client_pid=
stop_child(){
    local pid=$1 i
    [[ -n $pid ]] || return 0
    if kill -0 "$pid" 2>/dev/null; then
        kill -TERM "$pid" 2>/dev/null || true
        for ((i=0;i<60;i++)); do
            kill -0 "$pid" 2>/dev/null || break
            sleep .05
        done
        if kill -0 "$pid" 2>/dev/null; then kill -KILL "$pid" 2>/dev/null || true; fi
    fi
    wait "$pid" 2>/dev/null || true
}
cleanup(){
    local rc=$?
    trap - EXIT INT TERM
    stop_child "$client_pid"; stop_child "$server_pid"
    [[ ! -f $root/broker.log ]] || cat "$root/broker.log"
    rm -rf -- "$root"
    exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
# Disposable local credentials; broker may drop privileges when run by root.
chmod 755 "$root"
port=$("$probe")
[[ $port =~ ^[0-9]+$ ]] && (( port > 0 && port <= 65535 )) || exit 1
printf 'listener %s 127.0.0.1\npersistence false\n' "$port" > "$root/broker.conf"
if (( tls )); then
    openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=localhost \
        -addext subjectAltName=DNS:localhost -keyout "$root/key.pem" -out "$root/cert.pem" >/dev/null 2>&1
    mosquitto_passwd -b -c "$root/passwords" workers-test workers-test-password
    chmod 644 "$root/"{key.pem,cert.pem,passwords}
    printf 'allow_anonymous false\npassword_file %s/passwords\ncertfile %s/cert.pem\nkeyfile %s/key.pem\n' "$root" "$root" "$root" >> "$root/broker.conf"
else
    echo 'allow_anonymous true' >> "$root/broker.conf"
fi
start(){
    local i
    "$broker" -c "$root/broker.conf" >> "$root/broker.log" 2>&1 & server_pid=$!
    for ((i=0;i<100;i++)); do
        kill -0 "$server_pid" 2>/dev/null || { echo 'broker exited before ready' >&2; return 1; }
        if timeout .2 "$probe" "$port"; then
            sleep .05
            kill -0 "$server_pid" 2>/dev/null || return 1
            return 0
        fi
        sleep .05
    done
    echo 'broker readiness timeout' >&2; return 1
}
start
host=127.0.0.1; scheme=mqtt
if (( tls )); then scheme=mqtts; fi
case "$mode" in tls|bad-auth) host=localhost;; esac
args=("$scheme://$host:$port" "$mode" "$root")
if (( tls )); then args+=("$root/cert.pem"); fi
if [[ $mode != cgroup ]]; then unset WORKERS_TEST_MQTT_THREADED_PARENT; fi
"$client" "${args[@]}" & client_pid=$!
deadline=$((SECONDS+75))
while kill -0 "$client_pid" 2>/dev/null; do
    (( SECONDS < deadline )) || { echo 'MQTT client test timeout' >&2; exit 1; }
    kill -0 "$server_pid" 2>/dev/null || { echo 'broker exited during test' >&2; exit 1; }
    if [[ -e $root/restart && ! -e $root/restarted ]]; then
        stop_child "$server_pid"; server_pid=
        sleep .5; start; touch "$root/restarted"
    fi
    sleep .05
done
rc=0; wait "$client_pid" || rc=$?; client_pid=
# A client exit 77 is a failure, not a harness prerequisite skip.
(( rc == 0 )) || { echo "MQTT client test failed: $rc" >&2; exit 1; }
kill -0 "$server_pid" 2>/dev/null || { echo 'broker exited during test' >&2; exit 1; }
