#!/bin/sh
# No Android services or installed package data used.
set -eu
base=$(cd "$(dirname "$0")/.." && pwd)
d=$(mktemp -d "${TMPDIR:-/tmp}/cp-catalog.XXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir -p "$d/bin" "$d/mod"; cp "$base/module/app-catalog.sh" "$d/mod/"
export MOCKROOT="$d"; PATH="$d/bin:$PATH"; export PATH
shell=$(command -v sh)
for program in pm cmd app_process am getprop; do printf '#!%s\n' "$shell" > "$d/bin/$program"; done
printf 'echo 10\n' >> "$d/bin/am"
printf 'echo zh-CN\n' >> "$d/bin/getprop"
cat >> "$d/bin/pm" <<'SH'
[ ! -f "$MOCKROOT/failpm" ] || exit 1
[ "$1 $2" = 'list packages' ] || exit 1
# A forwarded stdout can be a pipe but not a private module file.
if [ -e "$MOCKROOT/pipeOnly" ] && [ -f /proc/self/fd/1 ]; then exit 1; fi
if [ -e "$MOCKROOT/partial" ]; then printf 'package:/data/app/bad.apk=com.partial\n'; exit 1; fi
shift 2
case "$*" in
 '--user current') printf 'package:com.game\n';;
 '-f --user current') [ ! -e "$MOCKROOT/noPaths" ] || exit 1; printf 'package:/data/app/%s/base.apk=com.game\n' "$(cat "$MOCKROOT/version")";;
 *) exit 1;;
esac
SH
cat >> "$d/bin/cmd" <<'SH'
if [ -e "$MOCKROOT/cmdOnly" ]; then
  [ "$*" = 'package list packages -f --user current' ] && [ -p /proc/self/fd/1 ] || exit 1
  printf 'package:/data/app/fallback/base.apk=com.game\n'
  exit 0
fi
[ ! -e "$MOCKROOT/pipeOnly" ] && [ ! -e "$MOCKROOT/partial" ] || exit 1
[ "$*" = 'package list packages --user current' ] || exit 1
printf 'package:com.fallback\n'
SH
cat >> "$d/bin/app_process" <<'SH'
[ "$1 $2" = '/system/bin AppLabels' ] && [ "$CLASSPATH" = "$MOCKROOT/mod/bin/app-labels.jar" ] || exit 1
if [ -e "$MOCKROOT/cmdOnly" ]; then
  [ "$(cat)" = 'package:/data/app/fallback/base.apk=com.game' ] || exit 1
elif [ -e "$MOCKROOT/noPaths" ]; then grep -q '^package:com.game$' || exit 1
else grep -q '^package:/data/app/.*/base.apk=com.game$' || exit 1; fi
case "$3" in
  --system) [ "$4" = 10 ] || exit 1
    printf '.\n' >> "$MOCKROOT/systemCount"
    [ ! -e "$MOCKROOT/systemFailed" ] || exit 1;;
  --apk) printf '.\n' >> "$MOCKROOT/apkCount";;
  *) exit 1;;
esac
printf '.\n' >> "$MOCKROOT/count"
[ ! -e "$MOCKROOT/broken" ] || exit 1
if [ -e "$MOCKROOT/empty" ]; then printf '#counts\t0\t0\n.\n'; exit 0; fi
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
[ "$(run labels)" = "$expected" ]; [ "$(wc -l < "$d/count" | tr -d ' ')" = 4 ]
[ "$(run labels refresh)" = "$expected" ]; [ "$(wc -l < "$d/count" | tr -d ' ')" = 5 ]
touch "$d/systemFailed"; [ "$(run labels refresh)" = "$expected" ]
[ "$(wc -l < "$d/apkCount" | tr -d ' ')" = 2 ]
rm "$d/systemFailed"; touch "$d/noPaths"; [ "$(run labels)" = "$expected" ]
touch "$d/empty"; if run index refresh > "$d/bad"; then exit 1; else [ "$?" -eq 12 ]; fi
rm "$d/empty"; [ "$(run labels)" = "$expected" ]
idx=$(run index); digest=$(printf '%s' "$idx" | cut -f2 | sed -n '1p')
[ "$(run page "$digest" 0)" = "$expected" ]
if run page "$digest" 1 || run page 'broken' 0 || run page "$digest" 'x'; then exit 1; fi
touch "$d/pipeOnly"
[ "$(run packages | cat)" = "$(printf 'package:com.game\n.')" ]
run index refresh > "$d/pipe-index"
[ "$(run page "$digest" 0)" = "$expected" ]
rm "$d/noPaths"
run index refresh > "$d/pipe-index"
[ "$(run page "$digest" 0)" = "$expected" ]
touch "$d/partial" "$d/cmdOnly"
run index refresh > "$d/pipe-index"
[ "$(run page "$digest" 0)" = "$expected" ]
rm "$d/cmdOnly"
cp "$d/mod/runtime/app-labels.cache" "$d/saved"
if run index refresh > "$d/bad"; then exit 1; else [ "$?" -eq 10 ]; fi
[ ! -s "$d/bad" ] && cmp "$d/saved" "$d/mod/runtime/app-labels.cache" || exit 1
echo 'PASS: current-user package catalog, fallback, label cache, pipe-only output and partial failures'
