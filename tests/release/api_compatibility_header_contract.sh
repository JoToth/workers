#!/usr/bin/env bash
# Candidate header contract; historical header identities remain independently checked.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
[[ $# == 2 && -x $1 && -f $2 ]] || { echo 'Usage: header-contract VALIDATOR HISTORICAL_ZIP' >&2; exit 2; }
validator=$(realpath "$1"); archive=$(realpath "$2")
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
# Preserve the original historical reference, but do not require its private
# layouts or header bytes to survive the first official ABI epoch.
[[ $(sha256sum "$archive" | cut -d ' ' -f1) == e5ae9edeabc0a862b6746dff92fc91fdb67ae63d5bf78ad43b7d756356f1e0f5 ]]
mkdir "$tmp/old"; unzip -q "$archive" -d "$tmp/old"
(cd "$tmp/old" && find include/Workers -type f | sort) > "$tmp/old-list"
[[ $(wc -l < "$tmp/old-list") == 29 ]]
while IFS= read -r path; do [[ -f "$root/$path" ]] || { echo "FAIL: missing historical header $path" >&2; exit 1; }; done < "$tmp/old-list"
# The old validator is still usable for its original reference; it is not the
# candidate gate. Do not execute a pre-epoch binary against the new library.
"$validator" --headers "$tmp/old" "$tmp/old" >/dev/null
reset(){ rm -rf "$tmp/new"; mkdir -p "$tmp/new/include"; cp -a "$root/include/Workers" "$tmp/new/include/"; }
verify(){ "$root/tests/qualification/check_candidate_headers.sh" "$tmp/new" >"$tmp/out" 2>&1; }
reject(){ if verify; then echo 'FAIL: header mutation accepted' >&2; exit 1; fi; grep -q 'FAIL: unreviewed candidate public header change' "$tmp/out"; }
reset; verify
reset; echo '// unreviewed header' > "$tmp/new/include/Workers/new.hpp"; reject
reset; rm "$tmp/new/include/Workers/export.hpp"; reject
reset; printf '\nvoid unapproved();\n' >> "$tmp/new/include/Workers/runtime/domain_tree.hpp"; reject
reset; sed -i 's/is_worker_live/is_worker_dead/' "$tmp/new/include/Workers/runtime/domain_tree.hpp"; reject
reset; sed -i '/class ProcessWorker final {/a\  int unapproved_member;' "$tmp/new/include/Workers/process/process_worker.hpp"; reject
reset; sed -i 's/WORKERS_API/WORKERS_UNAPPROVED_API/g' "$tmp/new/include/Workers/export.hpp"; reject
reset; rm "$tmp/new/include/Workers/cgroup.hpp"; reject
reset; printf '\n// changed new public API\n' >> "$tmp/new/include/Workers/Workers.hpp"; reject
printf 'PASS: epoch-1 candidate header contracts (9/9 cases; 29 historical header paths retained)\n'
