#!/bin/sh
# No Android services or installed package data used.
set -eu
base=$(cd "$(dirname "$0")/.." && pwd)
d=$(mktemp -d "${TMPDIR:-/tmp}/cp-catalog.XXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir -p "$d/bin" "$d/mod"; cp "$base/module/app-catalog.sh" "$d/mod/"
export MOCKROOT="$d"; PATH="$d/bin:$PATH"; export PATH
shell=$(command -v sh)
for program in pm cmd app_process; do printf '#!%s\n' "$shell" > "$d/bin/$program"; done
cat >> "$d/bin/pm" <<'SH'
[ ! -f "$MOCKROOT/failpm" ] || exit 1
[ "$1 $2" = 'list packages' ] || exit 1
shift 2
case "$*" in
 '--user current') printf 'package:com.game\n';;
 '-f --user current') printf 'package:/data/app/%s/base.apk=com.game\n' "$(cat "$MOCKROOT/version")";;
 *) exit 1;;
esac
SH
cat >> "$d/bin/cmd" <<'SH'
[ "$*" = 'package list packages --user current' ] || exit 1
printf 'package:com.fallback\n'
SH
cat >> "$d/bin/app_process" <<'SH'
[ "$1 $2" = '/system/bin AppLabels' ] && [ "$CLASSPATH" = "$MOCKROOT/mod/bin/app-labels.jar" ] || exit 1
grep -q '^package:/data/app/.*/base.apk=com.game$' || exit 1
printf '.\n' >> "$MOCKROOT/count"
[ ! -e "$MOCKROOT/broken" ] || exit 1
printf 'com.game\t三角洲行动\n.\n'
SH
chmod +x "$d/bin/"*; echo 1 > "$d/version"
run() { sh "$d/mod/app-catalog.sh" "$@"; }
[ "$(run packages)" = "$(printf 'package:com.game\n.')" ]; touch "$d/failpm"
[ "$(run packages)" = "$(printf 'package:com.fallback\n.')" ]; rm "$d/failpm"
expected=$(printf 'com.game\t三角洲行动\n.')
[ "$(run labels)" = "$expected" ]; [ "$(run labels)" = "$expected" ]; [ "$(wc -l < "$d/count" | tr -d ' ')" = 1 ]
echo 2 > "$d/version"; touch "$d/broken"
if run labels > "$d/bad"; then exit 1; fi
[ ! -s "$d/bad" ]; rm "$d/broken"
[ "$(run labels)" = "$expected" ]; [ "$(wc -l < "$d/count" | tr -d ' ')" = 3 ]
[ "$(run labels refresh)" = "$expected" ]; [ "$(wc -l < "$d/count" | tr -d ' ')" = 4 ]
echo 'PASS: current-user package catalog, fallback, label cache, update invalidation and retry'
