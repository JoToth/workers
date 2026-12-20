#!/usr/bin/env bash
# Classic gcov/awk report. Production lines are aggregated across independent
# instrumentation instances, retaining a strict 100% executable-line gate.
set -euo pipefail
if (( $# != 6 )); then
  echo 'Usage: gcov_report.sh ROOT BUILD RAW REPORT UNCOVERED SUMMARY' >&2; exit 2
fi
root="$(cd "$1" && pwd -P)"; build="$(cd "$2" && pwd -P)"
raw="$3"; report="$4"; uncovered="$5"; summary="$6"
for tool in gcov awk find sort mktemp; do
  command -v "$tool" >/dev/null || { echo "Coverage tool missing: $tool" >&2; exit 2; }
done
mkdir -p "$raw" "$(dirname "$report")" "$(dirname "$uncovered")" "$(dirname "$summary")"
scratch="$(mktemp -d)"; trap 'rm -rf -- "$scratch"' EXIT
: > "$summary"; : > "$uncovered"; : > "$scratch/missing.txt"; : > "$scratch/list.tsv"
mapfile -d '' -t objects < <(find "$build" -name '*.gcno' -type f \( -path '*/CMakeFiles/Workers.dir/*' -o -path '*/CMakeFiles/workers_process.dir/*' -o -path '*/CMakeFiles/workers_policy_launcher.dir/*' -o -path '*/CMakeFiles/workers_isolation_launcher.dir/*' -o -path '*/CMakeFiles/workers_policy_launcher_fault_fixture.dir/*' -o -path '*/CMakeFiles/workers_process_tests.dir/*' -o -path '*/CMakeFiles/workers_tcp_syscall_fault_tests.dir/*' -o -path '*/tests/*CMakeFiles/*.dir/*' \) -print0 | sort -z)
if (( ${#objects[@]} == 0 )); then
  echo 'Coverage gate FAILED: no production instrumented objects.' >&2; exit 3
fi
for i in "${!objects[@]}"; do
  gcno="${objects[$i]}"; gcda="${gcno%.gcno}.gcda"
  [[ -f "$gcda" ]] || printf '%s\n' "${gcda#"$build"/}" >> "$scratch/missing.txt"
  # Separate directories prevent gcov output basename collisions.
  work="$scratch/obj_$i"; mkdir -p "$work"
  ln -s "$root/src" "$work/src"
  [[ ! -d "$root/include" ]] || ln -s "$root/include" "$work/include"
  if ! (cd "$work" && gcov -b -c -p -s "$root" "$gcno") >> "$summary" 2>&1; then
    echo "Coverage gate FAILED: gcov failed: $gcno" >&2; exit 3
  fi
  find "$work" -name '*.gcov' -type f -print >> "$scratch/list.tsv"
done
[[ -s "$scratch/list.tsv" ]] || { echo 'Coverage gate FAILED: gcov produced no reports.' >&2; exit 3; }
# Single awk process parses all classic gcov files, resolves relative Source
# entries using the compilation cwd (root for CMake builds), aggregates counts
# by (canonical production source, line), and writes deterministic summaries.
# A gcov "=====" exception-only counter is treated as uncovered, like JSON 0.
set +e
LC_ALL=C awk -v root="$root" -v uncovered="$uncovered" -v report="$report" -v missingfile="$scratch/missing.txt" '
function trim(x) {sub(/^[[:space:]]+/, "", x); sub(/[[:space:]]+$/, "", x); return x}
function escape_md(x) {gsub(/\|/, "\\\\|", x); gsub(/`/, "\\\\`", x); return x}
function canonical(path,   count,parts,stack,n,i,t) {
  n=split(path,parts,"/"); count=0
  for(i=1;i<=n;i++) {
    t=parts[i]
    if(t=="" || t==".") continue
    if(t=="..") {if(count>0) count--; continue}
    stack[++count]=t
  }
  path=""; for(i=1;i<=count;i++) path=path "/" stack[i]
  return path
}
function read_source(path, num,    line, i) {
  if(!(path in loaded)) {
    loaded[path]=1; i=0
    while((getline line < (root "/" path))>0) source[path SUBSEP (++i)]=line
    close(root "/" path)
  }
  return trim(source[path SUBSEP num])
}
function ingest(file,   line,parts,source_file,cwd,source_path,rel,number,state,counter,key,raw) {
  source_file=""; cwd=root
  while((getline line < file)>0) {
    split(line,parts,":")
    if(parts[2]+0==0 && parts[3]=="Source") { source_file=substr(line,index(line,"Source:")+7); continue }
    if(parts[2]+0==0 && parts[3]=="Graph") continue
    if(parts[2]+0==0 && parts[3]=="Data") continue
    state=trim(parts[1]); number=trim(parts[2]);
    if(number !~ /^[0-9]+$/ || number==0) continue
    if(state !~ /^[0-9]+\*?$/ && state!="#####" && state!="=====") continue
    if(source_file=="") continue
    if(substr(source_file,1,1)=="/") source_path=canonical(source_file)
    else source_path=canonical(root "/" source_file)
    if(index(source_path,root "/src/")==1 || index(source_path,root "/include/Workers/")==1) {
      rel=substr(source_path,length(root)+2)
      key=rel SUBSEP number
      executable[key]=1
      filepart[key]=rel; numpart[key]=number+0
      if(state ~ /^[0-9]/) {counter=state+0; hits[key]+=counter}
    }
  }
  close(file)
}
{ ingest($0) }
END {
  # Stable order supplied through sort below; report source row order not semantic.
  for(k in executable) {
    f=filepart[k]; n=numpart[k]; c=hits[k]+0
    total++; filetotal[f]++; files[f]=1
    if(c>0) {covered++; filecovered[f]++}
    else {missed++; code=read_source(f,n); print f "\t" n "\t" code >> uncovered}
  }
  if(missed==0) printf "" > uncovered
  if(total==0) {print "Coverage gate FAILED: no executable production lines found." > "/dev/stderr"; exit 3}
  pct=(total ? 100*covered/total : 0)
  print "# Workers production source coverage\n" > report
  print "| Metric | Result |\n|---|---:|" >> report
  printf "| Executable lines | %d |\n| Covered lines | %d |\n| Uncovered lines | %d |\n| Line coverage | %.2f%% |\n\n",total,covered,missed,pct >> report
  print "Production-only executable lines under `src/` and `include/Workers/` are counted." >> report
  print "Independent instrumented copies of the same production source are aggregated by source path and line number, without counting a line twice." >> report
  print "The gate requires **100% executable-line coverage**. Branch coverage is diagnostic only.\n" >> report
  count=0; while((getline m < missingfile)>0) {count++; missing[++mcount]=m}; close(missingfile)
  printf "Instrumented objects with no execution data: **%d**.\n\n",count >> report
  print "## Files\n\n| Source | Covered / executable | Line coverage |\n|---|---:|---:|" >> report
  for(f in files) printf "| `%s` | %d/%d | %.2f%% |\n",f,filecovered[f],filetotal[f],100*filecovered[f]/filetotal[f] >> report
  print "\n## Instrumented objects never executed\n" >> report
  if(!count) print "None." >> report
  for(i=1;i<=mcount;i++) printf "- `%s`\n",missing[i] >> report
  print "\n## Uncovered executable lines\n" >> report
  if(!missed) print "None." >> report
  else {
    print "| Source | Line | Code |\n|---|---:|---|" >> report
    close(uncovered)
    while((getline m < uncovered)>0) {split(m,parts,"\t"); printf "| `%s` | %s | `%s` |\n",parts[1],parts[2],escape_md(parts[3]) >> report}
    close(uncovered)
  }
  printf "Workers production line coverage: %.2f%% (%d/%d; uncovered: %d)\n",pct,covered,total,missed
  printf "Report: %s\n",report
  if(count) {
    printf "Instrumented objects without .gcda (counted as zero): %d\n",count
    for(i=1;i<=mcount;i++) printf "Missing .gcda: %s\n",missing[i]
  }
  if(missed) printf "Coverage gate FAILED: %d uncovered executable lines.\n",missed > "/dev/stderr"
  else print "Coverage gate PASSED"
  exit(missed ? 1 : 0)
}' "$scratch/list.tsv"
# Sort diagnostics after the gate in case awk exited with coverage failure.
rc=$?
set -e
if [[ -f "$uncovered" ]]; then
  LC_ALL=C sort -t $'\t' -k1,1 -k2,2n "$uncovered" -o "$uncovered"
fi
if (( rc == 1 )); then
  echo 'Uncovered executable production lines (source:line: code):' >&2
  while IFS=$'\t' read -r source line code; do
    printf '%s:%s: %s\n' "$source" "$line" "$code" >&2
  done < "$uncovered"
  echo "Uncovered lines TSV: $uncovered" >&2
fi
exit "$rc"
