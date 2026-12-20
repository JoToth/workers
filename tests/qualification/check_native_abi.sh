#!/usr/bin/env bash
# Epoch-1 candidate ABI inventory and exact four-mode installed-consumer evidence.
# MQTT-default matrix remains OFF; explicit ON is a separate fresh install gate.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
[[ $# == 4 || $# == 5 ]] || { echo "Usage: $0 WORK RELEASE_PREFIX_OR_DASH EVIDENCE NATIVE_VALIDATOR [OFF|ON]" >&2; exit 2; }
work=$1; release=$2; evidence=$3; validator=$4; jobs=${WORKERS_BUILD_JOBS:-8}; mqtt=${5:-OFF}
[[ $mqtt == OFF || $mqtt == ON ]] || { echo 'FAIL: MQTT mode must be OFF or ON' >&2; exit 2; }
if [[ $mqtt == ON ]]; then
 [[ $release == - ]] || { echo 'FAIL: MQTT ON requires fresh installs, not reuse' >&2; exit 2; }
 export PATH="$PATH:/usr/local/sbin:/usr/sbin:/sbin"
 for tool in pkg-config mosquitto mosquitto_passwd openssl; do
   command -v "$tool" >/dev/null || { echo "BLOCKED: MQTT installed gate missing $tool" >&2; exit 3; }
 done
 pkg-config --exists 'libmosquitto >= 2.0' || { echo 'BLOCKED: libmosquitto development dependency >= 2.0 required' >&2; exit 3; }
fi
[[ ! -e $work && ! -L $work && -x $validator ]] || { echo 'FAIL: ABI work must be fresh and validator executable' >&2; exit 2; }
mkdir -p "$work" "$evidence"
work=$(realpath "$work"); evidence=$(realpath "$evidence"); validator=$(realpath "$validator")
[[ $release == - ]] || release=$(realpath "$release")
"$root/tests/qualification/check_candidate_headers.sh" "$root"
# Historical headers are retained as source audit evidence only.
# The final qualified 1.0.0 artifacts, not a pre-release build, will be the
# compatibility reference for future releases in ABI epoch 1.
build(){
 local src=$1 dest=$2 process=$3 tls=$4
 cmake -S "$src" -B "$dest/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_FETCH_CATCH2=OFF -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_ENABLE_COVERAGE=OFF -DWORKERS_ENABLE_MULTINODE=ON -DWORKERS_ENABLE_TCP=ON -DWORKERS_ENABLE_MQTT="$mqtt" -DWORKERS_ENABLE_PROCESS_RUNTIME="$process" -DWORKERS_ENABLE_TLS="$tls" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_PREFIX="$dest/install"
 cmake --build "$dest/build" --parallel "$jobs"
 cmake --install "$dest/build"
 rm -rf -- "$dest/build"
}
libdir(){
 local prefix=$1; local -a paths
 mapfile -d '' -t paths < <(find "$prefix" -name libWorkers.so -print0)
 [[ ${#paths[@]} == 1 ]] || { echo "FAIL: missing or ambiguous libWorkers.so: $prefix" >&2; return 1; }
 dirname "${paths[0]}"
}
symbols(){
 local path=$1 dest=$2; local -a flags=()
 [[ $path != *.so ]] || flags=(-D)
 nm "${flags[@]}" -g --defined-only --format=posix "$path" | awk 'NF>=2 && length($2)==1 && $1 !~ /:$/ {print $1}' | sort -u > "$dest"
 [[ -s $dest ]]
}
for mode in core process tls combined; do
 process=OFF; tls=OFF; [[ $mode != process && $mode != combined ]] || process=ON; [[ $mode != tls && $mode != combined ]] || tls=ON
 reuse=0
 if [[ $release != - && ( $mode == core || $mode == combined ) ]]; then
   reuse=1; new="$release/$([[ $mode == core ]] && echo core || echo process)"
 else
   build "$root" "$work/new-$mode" "$process" "$tls"; new="$work/new-$mode/install"
 fi
 b=$(libdir "$new")
 report="$work/abi-$mode"; mkdir "$report"
 if [[ $mqtt == ON ]]; then
   pkg-config --modversion libmosquitto > "$report/libmosquitto-version.txt"
   sha256sum "$b/libWorkers.so.1.0.0" > "$report/library.sha256.txt"
 fi
 libs=(libWorkers.so); [[ $process == OFF ]] || libs+=(libworkers_process.a)
 for name in "${libs[@]}"; do
   symbols "$b/$name" "$report/$name.candidate.txt"
   printf 'ABI abi-%s %s: %s candidate symbols (not a frozen reference)\n' "$mode" "$name" "$(wc -l < "$report/$name.candidate.txt")"
   if [[ $name == *.so ]]; then
     [[ $(readelf -d "$b/$name" | sed -n 's/.*(SONAME).*\[\(.*\)\].*/\1/p') == libWorkers.so.1 ]] || { echo "FAIL: wrong SONAME $b/$name" >&2; exit 1; }
     readelf -d --wide "$b/$name" > "$report/$name.dynamic.txt"
     if [[ $mqtt == ON ]]; then
       grep -Eq '\(NEEDED\).*\[libmosquitto\.so(\.[0-9]+)*\]' "$report/$name.dynamic.txt" || { echo 'FAIL: MQTT-enabled shared library missing libmosquitto NEEDED' >&2; exit 1; }
       ldd "$b/$name" > "$report/$name.linkage.txt"
       grep -Eq 'libmosquitto\.so(\.[0-9]+)*[[:space:]]+=>[[:space:]]+/' "$report/$name.linkage.txt" && ! grep -Fq 'not found' "$report/$name.linkage.txt" || { echo 'FAIL: MQTT dependency unresolved' >&2; exit 1; }
     fi
   fi
 done
 consumer="$work/installed-$mode"; extra=()
 # Local Git source integration was already qualified in MQTT OFF. The ON
 # gate is strictly installed-package evidence, with no duplicate source fetch.
 [[ $mode != combined || $mqtt == ON ]] || extra=(-DWORKERS_SOURCE_ROOT="$root" -DWORKERS_CONSUMER_JOBS="$jobs")
 cmake -S "$root/tests/compat/installed_api" -B "$consumer" -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$b/cmake/Workers" -DEXPECT_PROCESS="$process" -DEXPECT_TLS="$tls" -DEXPECT_MQTT="$mqtt" "${extra[@]}"
 cmake --build "$consumer" --parallel "$jobs"
 ctest --test-dir "$consumer" --no-tests=error --output-on-failure --output-junit "$consumer/results.xml" -j 1 |& tee "$consumer/ctest.log"
 validation_mode=$mode
 [[ $mqtt == OFF ]] || validation_mode="$mode-mqtt"
 "$validator" --installed "$validation_mode" "$consumer/ctest.log" "$consumer/Testing/Temporary/LastTest.log"
 mkdir "$evidence/$mode"
 cp "$report/"*.txt "$consumer/results.xml" "$consumer/ctest.log" "$consumer/Testing/Temporary/LastTest.log" "$evidence/$mode/"
 rm -rf -- "$report" "$consumer"
 [[ $reuse == 1 ]] || rm -rf -- "$work/new-$mode"
done
if [[ $mqtt == ON ]]; then
 echo 'PASS: epoch-1 candidate four-mode ABI inventory and installed package gate (56/56 consumer tests; MQTT ON)'
else
 echo 'PASS: epoch-1 candidate four-mode ABI inventory and installed package gate (45/45 consumer tests; MQTT OFF)'
fi
echo 'NOTE: final release ABI reference not frozen; no cross-version binary compatibility claimed.'
