#!/usr/bin/env bash
# Capture distributions and their ABI metadata, not a second qualification run.
set -Eeuo pipefail
umask 077
export LC_ALL=C NO_COLOR=1 CLICOLOR=0
unset CLICOLOR_FORCE
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
[[ $# == 1 && -n $1 && $1 == /* ]] || { echo 'Set WORKERS_ABI_REFERENCE_DIR to an absolute, persistent directory outside the source tree.' >&2; exit 2; }
base=$(realpath -m -- "$1")
[[ $base != "$root" && $base != "$root/"* ]] || { echo 'Reference output must be outside the source tree and build directory.' >&2; exit 2; }
mkdir -p -- "$base"
base=$(cd "$base" && pwd -P)
[[ $base != "$root" && $base != "$root/"* ]] || exit 2
run=$(mktemp -d "$base/run-XXXXXXXX")
summary="$run/summary.txt"
work= phase=preflight mode=none archive= artifact_tmp=
# Log the exact failing command even when a test/grep returns 1 without text.
trap 'rc=$?; printf "ERROR: phase=%s mode=%s stage=%s line=%s exit=%s command=%s\n" "$phase" "$mode" "${capture_stage:-none}" "$LINENO" "$rc" "$BASH_COMMAND" >&2' ERR
stage(){ capture_stage=$1; printf '\n== %s ==\n' "$capture_stage"; }
fail(){ printf 'ERROR: stage=%s %s\n' "${capture_stage:-none}" "$*" >&2; return 1; }
finish(){
 local rc=$? tmp
 trap - EXIT INT TERM
 set +e
 if [[ -n $work ]]; then rm -rf -- "$work" || rc=1; fi
 if [[ -n $artifact_tmp ]]; then rm -f -- "$artifact_tmp"; fi
 if ((rc != 0)) || [[ $phase != complete ]]; then
   ((rc != 0)) || rc=1
   if [[ $phase == archive ]]; then
     sed -i '/^Overall: CAPTURED (exit: 0)$/d; /^Archive: /d' "$summary"
     [[ -z $archive ]] || rm -f -- "$archive" "$archive.sha256"
   fi
   printf 'Overall: INCOMPLETE (exit: %d; phase: %s; mode: %s)\n' "$rc" "$phase" "$mode" >> "$summary"
   if [[ -f $run/$mode/capture.log ]]; then tail -n 50 "$run/$mode/capture.log" >> "$summary"; fi
 fi
 tmp=$(mktemp "$base/.latest-XXXXXXXX") && cp "$summary" "$tmp" && mv -f -- "$tmp" "$base/latest-summary.txt" || rc=1
 cat "$summary"
 exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
printf 'Workers 1.0.0 ABI reference capture (not release authorization)\nRun: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
jobs=${WORKERS_BUILD_JOBS:-16}
[[ $jobs =~ ^[1-9][0-9]?$ ]] && ((jobs<=64)) || { echo 'Invalid WORKERS_BUILD_JOBS (1..64)' >> "$summary"; exit 2; }
(( EUID != 0 )) || { echo 'Ordinary nonroot user required' >> "$summary"; exit 3; }
[[ -z ${LD_PRELOAD:-}${LD_LIBRARY_PATH:-}${LD_AUDIT:-}${GCOV_PREFIX:-}${GCOV_PREFIX_STRIP:-} ]] || { echo 'Unset loader/coverage overrides' >> "$summary"; exit 3; }
for tool in cmake c++ nm readelf ldd tar gzip zgrep timeout pkg-config sha256sum realpath; do command -v "$tool" >/dev/null || { echo "Missing $tool" >> "$summary"; exit 3; }; done
pkg-config --exists 'libmosquitto >= 2.0' || { echo 'Missing libmosquitto development dependency >=2.0 (broker not used)' >> "$summary"; exit 3; }
phase=integrity
[[ -f $root/RELEASE-SHA256.txt && ! -L $root/RELEASE-SHA256.txt && ! -L $root/build ]] || exit 2
# Hash first, then copy only the manifest's regular files. Reject path traversal,
# symlink parents and duplicate rows rather than capturing local work material.
(cd "$root" && sha256sum --strict --quiet -c RELEASE-SHA256.txt)
cp "$root/RELEASE-SHA256.txt" "$run/RELEASE-SHA256.txt"
(cd "$run" && sha256sum RELEASE-SHA256.txt) >> "$summary"
sed 's/^[0-9a-f]\{64\}  //' "$run/RELEASE-SHA256.txt" > "$run/source-files.txt"
[[ -s $run/source-files.txt && $(wc -l < "$run/source-files.txt") == $(sort -u "$run/source-files.txt" | wc -l) ]] || exit 2
while IFS= read -r file; do
 [[ $file == ./* && $file != *'/../'* && $file != *'/..' && -f $root/$file && ! -L $root/$file ]] || exit 2
 [[ $(realpath -- "$root/$file") == "$root/${file#./}" ]] || exit 2
done < "$run/source-files.txt"
printf './RELEASE-SHA256.txt\n' >> "$run/source-files.txt"
mkdir -p -- "$root/build"
work=$(mktemp -d "$root/build/.abi-reference-XXXXXXXX")
mkdir "$work/source"
(cd "$root" && tar -cf - -T "$run/source-files.txt") | (cd "$work/source" && tar -xf -)
source="$work/source"
(cd "$source" && sha256sum --strict --quiet -c RELEASE-SHA256.txt && bash tests/qualification/check_candidate_headers.sh .)
{
 uname -srm; cmake --version; c++ --version; nm --version; readelf --version
 printf 'libmosquitto='; pkg-config --modversion libmosquitto
 if command -v openssl >/dev/null; then openssl version -a; fi
 if command -v git >/dev/null && [[ $(git -C "$root" rev-parse --show-toplevel 2>/dev/null || :) == "$root" ]]; then
   git -C "$root" rev-parse HEAD; git -C "$root" status --porcelain --untracked-files=no
 else echo 'Git identity unavailable (source manifest retained)'; fi
} > "$run/host-toolchain.txt"
cp "$source/tests/compat/installed_api/abi_layout_types.inc" "$run/abi_layout_types.inc"
printf 'mqtt\tmode\tpublic_type_rows\tshared_symbols\tstatic_process_symbols\n' > "$run/matrix.tsv"
phase=capture
capture(){
 local mqtt=$1 profile=$2 process=OFF tls=OFF d b install probe compiler nstatic=- rows capture_stage=initial
 [[ $profile != process && $profile != combined ]] || process=ON
 [[ $profile != tls && $profile != combined ]] || tls=ON
 d="$run/mqtt-${mqtt,,}-$profile"; b="$work/build"; install="$work/install"; probe="$work/probe"
 stage library-build
 cmake -S "$source" -B "$b" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
   -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_FETCH_CATCH2=OFF -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_BUILD_CLI=OFF -DWORKERS_ENABLE_COVERAGE=OFF \
   -DWORKERS_ENABLE_MULTINODE=ON -DWORKERS_ENABLE_TCP=ON -DWORKERS_ENABLE_MQTT="$mqtt" -DWORKERS_ENABLE_PROCESS_RUNTIME="$process" -DWORKERS_ENABLE_TLS="$tls" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_PREFIX="$install"
 cmake --build "$b" --parallel "$jobs"
 stage library-install
 cmake --install "$b"
 stage installed-header-and-compiler-identity
 cp "$b/CMakeCache.txt" "$d/library-cache.txt"
 cp "$b/compile_commands.json" "$d/library-compile-commands.json"
 # Installed Workers headers must match the source bytes; the actual installed
 # CMake consumer checks the feature-specific header count/inventory.
 while IFS= read -r -d '' header; do
   cmp "$header" "$source/include/Workers/${header#"$install/include/Workers/"}"
 done < <(find "$install/include/Workers" -type f -print0)
 compiler=$(sed -n 's/^CMAKE_CXX_COMPILER:[^=]*=//p' "$b/CMakeCache.txt")
 [[ -n $compiler && -x $compiler ]]
 [[ $("$compiler" -dumpmachine) == *linux* ]]
 "$compiler" --version > "$d/compiler-version.txt"
 "$compiler" -dumpmachine > "$d/compiler-target.txt"
 local shared="$install/lib/libWorkers.so.1.0.0" static="$install/lib/libworkers_process.a"
 [[ -f $shared && $(realpath "$install/lib/libWorkers.so") == "$shared" && $(realpath "$install/lib/libWorkers.so.1") == "$shared" ]]
 stage elf-and-symbol-inventory
 sha256sum "$shared" > "$d/library.sha256.txt"
 if [[ $process == ON ]]; then [[ -f $static ]]; sha256sum "$static" >> "$d/library.sha256.txt"; else [[ ! -e $static ]]; fi
 nm -D -g --defined-only --format=posix "$shared" | awk 'NF>=2 && length($2)==1 && $1 !~ /:$/ {print $1}' | sort -u > "$d/libWorkers.so.symbols.txt"
 [[ -s $d/libWorkers.so.symbols.txt ]]
 readelf -h -d --dyn-syms --version-info --wide "$shared" > "$d/libWorkers.so.elf.txt"
 [[ $(sed -n 's/.*(SONAME).*\[\(.*\)\].*/\1/p' "$d/libWorkers.so.elf.txt") == libWorkers.so.1 ]]
 ldd "$shared" > "$d/libWorkers.so.linkage.txt"
 if grep -Fq 'not found' "$d/libWorkers.so.linkage.txt"; then fail 'Unresolved shared-library dependency'; fi
 if [[ $mqtt == ON ]]; then
   grep -Eq '\(NEEDED\).*\[libmosquitto\.so(\.[0-9]+)*\]' "$d/libWorkers.so.elf.txt"
   grep -Eq 'libmosquitto\.so(\.[0-9]+)*[[:space:]]+=>[[:space:]]+/' "$d/libWorkers.so.linkage.txt"
 elif grep -Eq '\(NEEDED\).*\[libmosquitto\.so(\.[0-9]+)*\]' "$d/libWorkers.so.elf.txt"; then fail 'Unexpected libmosquitto dependency in MQTT-OFF build'; fi
 if [[ $process == ON ]]; then
   nm -g --defined-only --format=posix "$static" | awk 'NF>=2 && length($2)==1 && $1 !~ /:$/ {print $1}' | sort -u > "$d/libworkers_process.a.symbols.txt"
   [[ -s $d/libworkers_process.a.symbols.txt ]]; nstatic=$(wc -l < "$d/libworkers_process.a.symbols.txt")
   nm -g --defined-only --format=posix "$static" | gzip -c > "$d/libworkers_process.a.nm.txt.gz"
 fi
 # Installed files, including dependency/package metadata and symlink targets.
 stage installed-distribution-archive
 (cd "$install" && find . -type f -print0 | sort -z | xargs -0 sha256sum) > "$d/install.sha256.txt"
 (cd "$install" && find . -type l -printf '%p\t%l\n' | sort) > "$d/install-symlinks.tsv"
 (cd "$install" && sha256sum --strict --quiet -c "$d/install.sha256.txt")
 tar -C "$install" -czf "$d/installed-distribution.tar.gz" .
 tar -tzf "$d/installed-distribution.tar.gz" > "$d/install-files.txt"
 # The same compiler and installed target carry actual feature macros and
 # dependency include paths. No system-installed Workers can satisfy this.
 stage layout-probe-build
 cmake -S "$source/tests/compat/installed_api" -B "$probe" -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_CXX_COMPILER="$compiler" \
   -DWorkers_DIR="$install/lib/cmake/Workers" -DWORKERS_ABI_CAPTURE_ONLY=ON -DEXPECT_PROCESS="$process" -DEXPECT_TLS="$tls" -DEXPECT_MQTT="$mqtt"
 cmake --build "$probe" --target workers_abi_layout --parallel "$jobs"
 stage layout-probe-metadata
 cp "$probe/workers_abi_layout" "$d/layout-probe.elf"
 cp "$probe/CMakeCache.txt" "$d/layout-cache.txt"
 cp "$probe/compile_commands.json" "$d/layout-compile-commands.json"
 cp "$probe/abi-toolchain.txt" "$d/abi-toolchain.txt"
 # The imported include directory may carry a trailing slash or duplicate
 # equivalent entries. Compare canonical paths, never accept a foreign root.
 local includes_value inc canonical expected_include found=0
 includes_value=$(sed -n 's/^workers_includes=//p' "$d/abi-toolchain.txt")
 expected_include=$(realpath -e -- "$install/include")
 IFS=';' read -ra workers_includes <<< "$includes_value"
 for inc in "${workers_includes[@]}"; do
   [[ -n $inc ]] || continue
   canonical=$(realpath -e -- "$inc")
   [[ $canonical == "$expected_include" ]] || fail "Foreign Workers include path: $inc (expected $expected_include)"
   found=1
 done
 ((found == 1)) || fail "No installed Workers include path in abi-toolchain.txt: $includes_value"
 # GCC -H records the actual header chosen by preprocessing, including a
 # dependency found via a transitive or implicit system include directory.
 local actual_workers actual_syerror
 actual_workers=$(sed -nE 's/^[.]+ (.*\/Workers\/Workers\.hpp)$/\1/p' "$d/capture.log" | sort -u)
 [[ -n $actual_workers && $actual_workers != *$'\n'* ]] || fail "Expected one actual Workers.hpp path in GCC include trace: $actual_workers"
 [[ $(realpath -e -- "$actual_workers") == "$expected_include/Workers/Workers.hpp" ]] || fail "Probe included foreign Workers.hpp: $actual_workers"
 actual_syerror=$(sed -nE 's/^[.]+ (.*\/syerror\/SyError\.hpp)$/\1/p' "$d/capture.log" | sort -u)
 [[ -n $actual_syerror && $actual_syerror != *$'\n'* ]] || fail "Expected one actual SyError.hpp path in GCC include trace: $actual_syerror"
 actual_syerror=$(realpath -e -- "$actual_syerror")
 [[ $actual_syerror == */syerror/SyError.hpp ]] || fail "Unexpected SyError header path: $actual_syerror"
 printf 'Workers.hpp=%s\nSyError.hpp=%s\n' "$actual_workers" "$actual_syerror" > "$d/actual-header-paths.txt"
 stage layout-probe-execution
 timeout 30s "$probe/workers_abi_layout" > "$d/layout.tsv"
 timeout 30s "$probe/workers_abi_layout" --metadata > "$d/cxx-abi-macros.txt"
 grep -Eq '^gxx_abi_version=[0-9]+$' "$d/cxx-abi-macros.txt"
 grep -Eq '^glibcxx_cxx11_abi=[01]$' "$d/cxx-abi-macros.txt"
 stage layout-inventory-validation
 awk -F '[()]' -v p="$process" -v t="$tls" '$1=="ABI_CORE" || ($1=="ABI_PROCESS" && p=="ON") || ($1=="ABI_TLS" && t=="ON") { print $2 }' "$run/abi_layout_types.inc" | sort > "$d/layout-expected.txt"
 awk -F '\t' 'NR==1 {if($0!="type\tsize\talignment\tstandard_layout\tpolymorphic\ttrivially_copyable") exit 1; next} NF!=6 || $2 !~ /^[1-9][0-9]*$/ || $3 !~ /^[1-9][0-9]*$/ || $4 !~ /^[01]$/ || $5 !~ /^[01]$/ || $6 !~ /^[01]$/ {exit 1} {print $1} END{if(NR<2) exit 1}' "$d/layout.tsv" | sort > "$d/layout-observed.txt"
 diff -u "$d/layout-expected.txt" "$d/layout-observed.txt"
 rows=$(wc -l < "$d/layout-observed.txt")
 stage gcc-class-and-dwarf
 mapfile -d '' -t dumps < <(find "$probe" -type f -name '*.class' -print0)
 [[ ${#dumps[@]} == 1 && -s ${dumps[0]} ]] || fail "Expected one nonempty GCC class dump, got ${#dumps[@]}: ${dumps[*]}"
 gzip -c "${dumps[0]}" > "$d/gcc-class-layout.txt.gz"
 readelf --debug-dump=info --wide "$probe/workers_abi_layout" | gzip -c > "$d/dwarf-info.txt.gz"
 [[ $(zgrep -c 'DW_TAG_member' "$d/dwarf-info.txt.gz") -gt 0 && $(zgrep -c 'DW_AT_data_member_location' "$d/dwarf-info.txt.gz") -gt 0 ]]
 # Dependency headers may be installed independently rather than bundled.
 stage dependency-header-identity
 local header_root=${actual_syerror%/syerror/SyError.hpp}
 [[ -f $header_root/syerror/SyError.hpp ]] || fail "Cannot read actual SyError header: $actual_syerror"
 (cd "$header_root" && find -L syerror -type f -print0 | sort -z | xargs -0 sha256sum) > "$d/syerror-headers.sha256.txt"
 [[ -s "$d/syerror-headers.sha256.txt" ]]
 tar -C "$header_root" --dereference -czf "$d/syerror-headers.tar.gz" syerror
 stage record-matrix
 printf '%s\t%s\t%s\t%s\t%s\n' "$mqtt" "$profile" "$rows" "$(wc -l < "$d/libWorkers.so.symbols.txt")" "$nstatic" >> "$run/matrix.tsv"
 rm -rf -- "$b" "$install" "$probe"
}
for mqtt in OFF ON; do
 for profile in core process tls combined; do
   mode="mqtt-${mqtt,,}-$profile"; mkdir "$run/$mode"
   printf 'Capturing %s; log: %s\n' "$mode" "$run/$mode/capture.log"
   # Use a subshell with errexit, not a conditional function call (which would
   # silently disable errexit in the function body).
   (capture "$mqtt" "$profile") > "$run/$mode/capture.log" 2>&1
   printf 'PASS: %s (layout, ELF, hashes, installed distribution)\n' "$mode" >> "$summary"
 done
done
[[ $(wc -l < "$run/matrix.tsv") == 9 ]]
phase=archive
archive="$base/${run##*/}-abi-reference.tar.gz"
[[ ! -e $archive && ! -L $archive && ! -e $archive.sha256 && ! -L $archive.sha256 ]] || { archive=; exit 1; }
artifact_tmp=$(mktemp "$base/.abi-reference-XXXXXXXX.tar.gz")
printf 'PASS: all eight ABI configurations captured\nScope: candidate capture only; not release authorization or rerun of qualification.\nArchive: %s\nOverall: CAPTURED (exit: 0)\n' "$archive" >> "$summary"
(cd "$run" && find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS && sha256sum --strict --quiet -c SHA256SUMS)
tar -C "$run" -czf "$artifact_tmp" .
tar -tzf "$artifact_tmp" >/dev/null
mv -- "$artifact_tmp" "$archive"; artifact_tmp=
(cd "$base" && sha256sum "${archive##*/}" > "${archive##*/}.sha256")
phase=complete
