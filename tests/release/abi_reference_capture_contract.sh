#!/usr/bin/env bash
# Real ELF/archive mechanics with synthetic source/build inputs only. Never
# treat this as a Workers build or ABI evidence.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
repo="$tmp/source"; fake="$tmp/fake"; out="$tmp/out"; dependency="$tmp/dependency"
mkdir -p "$repo/tests/qualification" "$repo/tests/compat/installed_api" "$fake" "$dependency/include/syerror" "$dependency/lib" "$repo/include/Workers"
cp "$root/tests/qualification/capture_abi_reference.sh" "$repo/tests/qualification/"
printf '#!/bin/bash\nexit 0\n' > "$repo/tests/qualification/check_candidate_headers.sh"
printf 'ABI_CORE(FixtureCore)\nABI_PROCESS(FixtureProcess)\nABI_TLS(FixtureTls)\n' > "$repo/tests/compat/installed_api/abi_layout_types.inc"
printf 'synthetic header\n' > "$repo/include/Workers/Workers.hpp"
printf '/* synthetic dependency */\n' > "$dependency/include/syerror/SyError.hpp"
printf 'extern "C" int fixture_symbol(){return 1;}\n' > "$dependency/fixture.cpp"
c++ -shared -fPIC -Wl,-soname,libmosquitto.so.1 "$dependency/fixture.cpp" -o "$dependency/lib/libmosquitto.so.1"
c++ -c "$dependency/fixture.cpp" -o "$dependency/fixture.o"
export ABI_FIXTURE_DEP="$dependency" ABI_FIXTURE_CXX=$(command -v c++)
cat > "$fake/pkg-config" <<'MOCK'
#!/usr/bin/env bash
case $1 in --exists) exit 0;; --modversion) echo 2.0.21;; *) exit 2;; esac
MOCK
cat > "$fake/cmake" <<'MOCK'
#!/usr/bin/env bash
set -euo pipefail
case $1 in
 --version) echo 'synthetic CMake fixture';;
 --build) exit 0;;
 --install)
   b=$2
   get(){ sed -n "s/^$1=//p" "$b/CMakeCache.txt"; }
   install=$(get FIXTURE_INSTALL); mqtt=$(get FIXTURE_MQTT); process=$(get FIXTURE_PROCESS)
   mkdir -p "$install/lib/cmake/Workers" "$install/include/Workers"
   flags=(); if [[ $mqtt == ON || ${ABI_FIXTURE_BAD_DEP:-0} == 1 ]]; then flags=(-Wl,--no-as-needed -L"$ABI_FIXTURE_DEP/lib" -l:libmosquitto.so.1 -Wl,-rpath,"$ABI_FIXTURE_DEP/lib"); fi
   "$ABI_FIXTURE_CXX" -shared -fPIC -Wl,-soname,libWorkers.so.1 "$ABI_FIXTURE_DEP/fixture.cpp" "${flags[@]}" -o "$install/lib/libWorkers.so.1.0.0"
   ln -s libWorkers.so.1.0.0 "$install/lib/libWorkers.so.1"; ln -s libWorkers.so.1 "$install/lib/libWorkers.so"
   if [[ $process == ON ]]; then ar rcs "$install/lib/libworkers_process.a" "$ABI_FIXTURE_DEP/fixture.o"; fi
   printf 'synthetic header\n' > "$install/include/Workers/Workers.hpp";;
 -S)
   src=$2; b=$4; shift 4; install= mqtt= process= tls= probe=0
   for arg; do case $arg in
    -DCMAKE_INSTALL_PREFIX=*) install=${arg#*=};; -DWORKERS_ENABLE_MQTT=*) mqtt=${arg#*=};; -DWORKERS_ENABLE_PROCESS_RUNTIME=*) process=${arg#*=};; -DWORKERS_ENABLE_TLS=*) tls=${arg#*=};;
    -DWorkers_DIR=*) install=${arg#*=}; install=${install%/lib/cmake/Workers};; -DEXPECT_MQTT=*) mqtt=${arg#*=};; -DEXPECT_PROCESS=*) process=${arg#*=};; -DEXPECT_TLS=*) tls=${arg#*=};; -DWORKERS_ABI_CAPTURE_ONLY=ON) probe=1;; esac; done
   mkdir -p "$b"
   printf 'CMAKE_CXX_COMPILER:FILEPATH=%s\nFIXTURE_INSTALL=%s\nFIXTURE_MQTT=%s\nFIXTURE_PROCESS=%s\n' "$ABI_FIXTURE_CXX" "$install" "$mqtt" "$process" > "$b/CMakeCache.txt"
   echo '[]' > "$b/compile_commands.json"
   if ((probe)); then
      if [[ ${ABI_FIXTURE_BAD_INCLUDE:-0} == 1 ]]; then
        printf 'workers_includes=%s/include;%s/include\n' "$install" "$ABI_FIXTURE_DEP" > "$b/abi-toolchain.txt"
      else
        # Model duplicate/trailing-slash exported include paths, and an
        # indirectly discovered SyError include directory.
        printf 'workers_includes=%s/include/;%s/include\nsyerror_includes=\n' "$install" "$install" > "$b/abi-toolchain.txt"
      fi
      printf '. %s/include/Workers/Workers.hpp\n.. %s/include/syerror/SyError.hpp\n' "$install" "$ABI_FIXTURE_DEP" >&2
      {
        echo '#include <iostream>'; echo 'struct Fixture { int member; }; Fixture instance;'
        echo 'int main(int argc,char**){if(argc==2){std::cout<<"gxx_abi_version=1\nglibcxx_cxx11_abi=1\n";return 0;}'
        echo 'std::cout<<"type\tsize\talignment\tstandard_layout\tpolymorphic\ttrivially_copyable\n";'
        if [[ ${ABI_FIXTURE_BAD_LAYOUT:-0} != 1 ]]; then echo 'std::cout<<"FixtureCore\t4\t4\t1\t0\t1\n";'; fi
        if [[ $process == ON ]]; then echo 'std::cout<<"FixtureProcess\t4\t4\t1\t0\t1\n";'; fi
        if [[ $tls == ON ]]; then echo 'std::cout<<"FixtureTls\t4\t4\t1\t0\t1\n";'; fi
        echo 'return instance.member;}'
      } > "$b/probe.cpp"
      "$ABI_FIXTURE_CXX" -g -gdwarf-4 -fno-eliminate-unused-debug-types -fdump-lang-class "$b/probe.cpp" -o "$b/workers_abi_layout"
   fi;;
 *) exit 2;;
esac
MOCK
chmod +x "$fake/"*
(cd "$repo" && find . -type f -print0 | sort -z | xargs -0 sha256sum > "$tmp/manifest" && cp "$tmp/manifest" RELEASE-SHA256.txt)
export PATH="$fake:$PATH" WORKERS_BUILD_JOBS=2
unset LD_PRELOAD LD_LIBRARY_PATH LD_AUDIT GCOV_PREFIX GCOV_PREFIX_STRIP
runner="$repo/tests/qualification/capture_abi_reference.sh"
bash "$runner" "$out" > "$tmp/ok.log" || { cat "$tmp/ok.log"; exit 1; }
grep -Fxq 'Overall: CAPTURED (exit: 0)' "$out/latest-summary.txt"
archive=$(sed -n 's/^Archive: //p' "$out/latest-summary.txt")
[[ -f $archive && -f $archive.sha256 ]]
(cd "$out" && sha256sum --quiet -c "${archive##*/}.sha256")
mkdir "$tmp/replay"; tar -xzf "$archive" -C "$tmp/replay"
(cd "$tmp/replay" && sha256sum --quiet -c SHA256SUMS)
[[ $(wc -l < "$tmp/replay/matrix.tsv") == 9 ]]
[[ -z $(find "$repo/build" -mindepth 1 -maxdepth 1 -name '.abi-reference-*' -print -quit) ]]
for fault in BAD_LAYOUT BAD_DEP BAD_INCLUDE; do
 dest="$tmp/fail-$fault"
 if env "ABI_FIXTURE_$fault=1" bash "$runner" "$dest" > "$tmp/fail-$fault.log"; then echo "FAIL: accepted $fault"; exit 1; fi
 grep -Fq 'Overall: INCOMPLETE' "$dest/latest-summary.txt"
 case $fault in BAD_LAYOUT) expected=layout-inventory-validation;; BAD_DEP) expected=elf-and-symbol-inventory;; BAD_INCLUDE) expected=layout-probe-metadata;; esac
 grep -Fq "stage=$expected" "$dest/latest-summary.txt"
 ! grep -Fq 'Overall: CAPTURED' "$dest/latest-summary.txt" || exit 1
 [[ -z $(find "$dest" -maxdepth 1 -name '*-abi-reference.tar.gz' -print -quit) ]]
 [[ -z $(find "$repo/build" -mindepth 1 -maxdepth 1 -name '.abi-reference-*' -print -quit) ]]
done
if bash "$runner" "$repo/build/ref" >/dev/null 2>&1; then echo 'FAIL: in-tree destination accepted'; exit 1; fi
[[ ! -e $repo/build/ref ]]
echo 'PASS: ABI capture archive, eight-mode inventory, missing layouts, unwanted dependencies, foreign include paths, diagnostic stages, cleanup and out-of-tree destination (synthetic only)'
