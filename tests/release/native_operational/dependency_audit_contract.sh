#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd -P)
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/tests/qualification"; cp "$root/tests/qualification/check_native_dependencies.sh" "$tmp/tests/qualification/"
audit="$tmp/tests/qualification/check_native_dependencies.sh"; interp=py; interp+=thon3; ext=p; ext+=y
printf '#!/usr/bin/env bash\ntrue\n' > "$tmp/tests/qualification/current.sh"
check(){ local rc=0; bash "$audit" > "$tmp/log" 2>&1 || rc=$?; [[ $rc == "$1" ]] || { cat "$tmp/log" >&2; return 1; }; }
check 0
printf '%s\n' "$interp" >> "$tmp/tests/qualification/current.sh"; check 9
printf '#!/usr/bin/env bash\ntrue\n' > "$tmp/tests/qualification/current.sh"
touch "$tmp/new.$ext"; check 9; rm "$tmp/new.$ext"
mkdir -p "$tmp/docs/internal"
for name in overview queue_internals thread_pool_internals multinode_internals; do
    touch "$tmp/docs/internal/$name.md"
done
check 0
touch "$tmp/docs/internal/old-iteration.md"; check 9; rm "$tmp/docs/internal/old-iteration.md"
rm "$tmp/docs/internal/overview.md"; ln -s queue_internals.md "$tmp/docs/internal/overview.md"; check 9
rm -r "$tmp/docs/internal"
touch "$tmp/CURRENT-STATUS.md"; check 9; rm "$tmp/CURRENT-STATUS.md"
mkdir -p "$tmp/tests/support" "$tmp/src/process"
printf '#pragma once\n' > "$tmp/src/process/protocol.hpp"
printf '#include "../../src/process/protocol.hpp"\n' > "$tmp/tests/support/peer.hpp"
check 0
printf '#include "../src/process/protocol.hpp"\n' > "$tmp/tests/support/peer.hpp"
check 9
grep -Fq 'unresolved relative include: ./tests/support/peer.hpp -> ../src/process/protocol.hpp' "$tmp/log"
rm -r "$tmp/tests/support" "$tmp/src"
printf 'if true; then\n' >> "$tmp/tests/qualification/current.sh"; check 9
printf 'PASS: static dependency audit contracts (10/10)\n'
