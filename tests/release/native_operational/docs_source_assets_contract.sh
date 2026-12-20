#!/usr/bin/env bash
# Real native source staging and synthetic HTML fixture checks, not a Doxygen verdict.
set -euo pipefail
export LC_ALL=C
[[ $# == 2 ]] || exit 2
checker=$(realpath "$1"); root=$(realpath "$2")
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
stage="$tmp/stage"; rendered="$tmp/html"
"$checker" --stage "$root" "$stage" > "$tmp/stage.log" 2>&1 || { cat "$tmp/stage.log" >&2; exit 1; }
cp -a "$stage/assets" "$rendered"
# Synthetic renderer output: only the asset checker is under test here.
while IFS= read -r href; do printf '<a href="%s">source fixture</a>\n' "$href"; done < "$stage/source-links.txt" > "$rendered/index.html"
# Synthetic pages with exactly the staged page/section edges. Real renderer is separate.
while IFS= read -r file; do touch "$rendered/$file"; printf '<html>fixture</html>\n' >> "$rendered/$file"; done < "$stage/rendered-pages.txt"
while IFS=$'\t' read -r from to; do printf '<a href="%s">page fixture</a>\n' "$to" >> "$rendered/$from"; done < "$stage/rendered-edges.tsv"
while IFS= read -r href; do
    if [[ $href == *'#'* ]]; then printf '<a id="%s"></a>\n' "${href#*#}" >> "$rendered/${href%%#*}"; fi
done < "$stage/rendered-links.txt"
count=0
check() { local want=$1 rc=0; shift; "$@" >"$tmp/check.log" 2>&1 || rc=$?; [[ $rc == "$want" ]] || { cat "$tmp/check.log" >&2; return 1; }; count=$((count+1)); }
check 0 "$checker" --check-rendered "$stage" "$rendered"
# Current source snapshot and page link inventory.
spec=source/docs/api/multinode_registry.md.html
check 0 test -s "$rendered/$spec"
check 0 grep -Fxq "$spec" "$stage/source-links.txt"
check 0 cmp "$stage/assets/$spec" "$rendered/$spec"
check 0 grep -Fq '<a href="source/docs/api/multinode_registry.md.html">Registry</a>' "$stage/pages/docs/api/namespace_workers.md"
page_name() { if [[ $1 == docs/index.md ]]; then printf 'index.html\n'; return; fi; sed -n '1s/.*{#\([^}]*\)}$/\1.html/p' "$stage/pages/$1"; }
check 0 grep -Fq "<a href=\"$(page_name docs/api/restart.md)\">Restart</a>" "$stage/pages/docs/api/namespace_workers.md"
# USE_MDFILE_AS_MAINPAGE assigns index itself; adding {#index} causes a real
# Doxygen 1.9.8 duplicate-label warning. Keep its title unchanged.
check 0 test "$(head -n1 "$stage/pages/docs/index.md")" = "$(head -n1 "$root/docs/index.md")"
check 1 grep -Fq '{#index}' "$stage/pages/docs/index.md"
check 0 test "$(grep -Fxc index.html "$stage/rendered-pages.txt")" -eq 1
check 0 grep -Fxq index.html "$stage/rendered-links.txt"
# All other pages still require exactly one explicit unique title ID.
while IFS= read -r page; do
    [[ $page != docs/index.md ]] || continue
    id=$(page_name "$page")
    [[ $id == workers_doc_*.html ]] && grep -Fxq "$id" "$stage/rendered-pages.txt" || exit 1
done < "$root/docs/current-pages.txt"
count=$((count+1))
check 0 test "$(wc -l < "$stage/rendered-pages.txt")" -eq "$(wc -l < "$root/docs/current-pages.txt")"
sed 's|Internal docs cover src/\*\* and contributor-oriented notes\.|Internal docs cover the source tree and contributor-oriented notes.|' "$root/include/Workers/doxygen_groups.hpp" > "$tmp/groups"
check 0 cmp "$tmp/groups" "$stage/headers/doxygen_groups.hpp"
check 1 grep -Fq 'src/**' "$stage/headers/doxygen_groups.hpp"
# Missing rendered page, anchor, and source-specific edge must fail independently.
file=$(page_name docs/api/restart.md)
mv "$rendered/$file" "$tmp/page"
check 1 "$checker" --check-rendered "$stage" "$rendered"
mv "$tmp/page" "$rendered/$file"
fragment=$(grep '#' "$stage/rendered-links.txt" | head -1)
file=${fragment%%#*}; anchor=${fragment#*#}; cp "$rendered/$file" "$tmp/page"
sed -i "\|id=\"$anchor\"|d" "$rendered/$file"
check 1 "$checker" --check-rendered "$stage" "$rendered"
cp "$tmp/page" "$rendered/$file"
IFS=$'\t' read -r file target < "$stage/rendered-edges.tsv"
cp "$rendered/$file" "$tmp/page"
sed -i "\|href=\"$target\"|d" "$rendered/$file"
check 1 "$checker" --check-rendered "$stage" "$rendered"
cp "$tmp/page" "$rendered/$file"
# Omitted, altered and unlinked assets must not pass.
mv "$rendered/$spec" "$tmp/saved"
check 1 "$checker" --check-rendered "$stage" "$rendered"
mv "$tmp/saved" "$rendered/$spec"
printf '\ncorruption\n' >> "$rendered/$spec"
check 1 "$checker" --check-rendered "$stage" "$rendered"
cp "$stage/assets/$spec" "$rendered/$spec"
cp "$rendered/index.html" "$tmp/complete"
sed -i "\|$spec|d" "$rendered/index.html"
check 1 "$checker" --check-rendered "$stage" "$rendered"
cp "$tmp/complete" "$rendered/index.html"
printf '<a href="source/not-in-inventory.html">unexpected</a>\n' >> "$rendered/index.html"
check 1 "$checker" --check-rendered "$stage" "$rendered"
printf 'PASS: source snapshot and link validation contracts (%s/%s; synthetic HTML only)\n' "$count" "$count"
