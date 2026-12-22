#!/bin/sh
# Offline fixture-only tests; no root or access to data/system required.
set -eu
root=$(CDPATH= cd "$(dirname "$0")/.." && pwd)
d=$(mktemp -d "${TMPDIR:-/tmp}/app-sync-test.XXXXXX")
super=
cleanup() {
  if [ -n "$super" ]; then kill -TERM "$super" 2>/dev/null || :; wait "$super" 2>/dev/null || :; fi
  rm -rf "$d"
}
trap cleanup EXIT
trap 'exit 1' TERM INT
mod=$d/mod
mkdir -p "$mod/bin" "$d/rom" "$d/tools"
cp "$root/module/app-sync.sh" "$root/module/service.sh" "$mod/"
${CC:-cc} -std=c11 -O2 -Wall -Wextra -Werror "$root/module/app-sync-parser.c" -o "$mod/bin/app-sync-parser"
export CP_SYNC_CLOUD=$d/cloud CP_SYNC_ROM_DIR=$d/rom
cache=$mod/runtime/cloud-apps.tsv
g=$d/rom/game_app_category_list_backup.xml
r=$d/rom/rhythmic_app_category_list_backup.xml
run() { sh "$mod/app-sync.sh"; }
fail() { echo "FAIL: $*" >&2; exit 1; }
reject() { if run > "$d/out" 2>&1; then fail "accepted $1"; fi; }
retains() { reject "$1"; cmp "$cache" "$d/good" || fail "changed cache on $1"; }
cat > "$g" <<'XML'
<display-config><game_app_category_list>
<game_app_category_emotion><item> aa.Old </item></game_app_category_emotion>
<game_app_category_night><item>aa.Old</item></game_app_category_night>
</game_app_category_list></display-config>
XML
reject 'incomplete ROM pair'; [ ! -e "$cache" ]
cat > "$r" <<'XML'
<display-config><rhythmic_app_category_list>
<rhythmic_app_category_image><item>aa.Shared</item></rhythmic_app_category_image>
<rhythmic_app_category_read><item>aa.Shared</item></rhythmic_app_category_read>
<rhythmic_app_category_read_v3><item>aa.Third</item></rhythmic_app_category_read_v3>
</rhythmic_app_category_list></display-config>
XML
echo 'user data' > "$mod/app-rules.conf"
run
printf 'aa.Old\tgame\tactive\naa.Shared\timage\tactive\naa.Shared\tread\tactive\naa.Third\tread\tactive\n' > "$d/expected"
cmp "$cache" "$d/expected" || fail 'ROM category extraction'
cat > "$d/xml" <<'XML'
<?xml version="1.0" encoding="UTF-8" standalone='yes'?>
<display-config><!-- <game_app_category_night item='no.fake'/> -->
<game_app_category>
<game_app_category_emotion
 item='bb.New' /><game_app_category_emotion package="bb.New"/>
<game_app_category_night package="bb.New"></game_app_category_night>
</game_app_category>
<rhythmic_app_category>
<rhythmic_app_category_image item="bb.New" />
<rhythmic_app_category_read package="aa.Shared"/>
</rhythmic_app_category>
<touch_cover_protection_game_app item="no.fake"/><irrelevant data="A &amp; B > C">other text</irrelevant>
</display-config>
XML
cp "$d/xml" "$CP_SYNC_CLOUD"
run
printf 'aa.Old\tgame\tremoved\naa.Shared\timage\tremoved\naa.Shared\tread\tactive\naa.Third\tread\tremoved\nbb.New\tgame\tactive\nbb.New\timage\tactive\n' > "$d/good"
cmp "$cache" "$d/good" || fail 'dynamic overlay'
run; cmp "$cache" "$d/good" || fail 'tombstones lost on second refresh'
sed 's/bb.New/aa.Old/g' "$d/xml" > "$CP_SYNC_CLOUD"; run
grep -Fx "$(printf 'aa.Old\tgame\tactive')" "$cache" >/dev/null || fail 'reappeared package not active'
cp "$d/xml" "$CP_SYNC_CLOUD"; run
sed -i '1a\
aa.Old\timage\tremoved' "$d/good"
cmp "$cache" "$d/good"
for expr in '/<rhythmic_app_category_read /d' '/<game_app_category_night /d' 's/aa.Shared/not_a_pkg/' \
  's@</display-config>@@' 's@</display-config>@</wrong>@' 's/no.fake"\//no.fake" bad\//' \
  's/aa.Shared"/aa.Shared" package="aa.Shared"/' 's/aa.Shared"/aa.Shared"item="aa.Shared"/' \
  's/other text/other \&unknown; text/' 's/aa.Shared"/aa.Shared" item="what.Else"/' \
  's@</display-config>@</display-config><bad/>@' 's/aa.Shared"/bad..Pkg"/' \
  's/display-config/wrongRoot/g' 's@<game_app_category>@<wrongGroup>@;s@</game_app_category>@</wrongGroup>@'; do
  sed "$expr" "$d/xml" > "$CP_SYNC_CLOUD"; retains "$expr"
done
cp "$d/xml" "$CP_SYNC_CLOUD"; printf '\000' >> "$CP_SYNC_CLOUD"; retains 'embedded NUL'
{ printf '<!DOCTYPE x>\n'; cat "$d/xml"; } > "$CP_SYNC_CLOUD"; retains 'DTD'
{ cat "$d/xml"; head -c 4194304 /dev/zero; } > "$CP_SYNC_CLOUD"; retains 'oversized cloud'
rm "$CP_SYNC_CLOUD"; retains 'missing cloud with ROM available'
# Exercise the actual system converter on synthetic input where available.
if command -v xml2abx >/dev/null && command -v abx2xml >/dev/null; then
  xml2abx "$d/xml" "$CP_SYNC_CLOUD"
  run; cmp "$cache" "$d/good" || fail 'ABX mismatch'
  n=$(wc -c < "$CP_SYNC_CLOUD"); head -c "$((n - 1))" "$CP_SYNC_CLOUD" > "$d/cut"
  mv "$d/cut" "$CP_SYNC_CLOUD"; retains 'truncated binary XML'
fi
# Invalid saved rows must not become successful empty history or trigger ROM.
cp "$d/xml" "$CP_SYNC_CLOUD"; printf 'bad cache\n' > "$cache"
reject 'invalid old cache'; grep -qx 'bad cache' "$cache"; cp "$d/good" "$cache"
touch "$mod/disable"; retains 'module disabled'; rm "$mod/disable"
[ "$(cat "$mod/app-rules.conf")" = 'user data' ] || fail 'changed manual rules'
[ ! -e "$mod/runtime/.app-sync-work" ] || fail 'left staging directory'

# Supervise a mock daemon and a mock six-hour sleep. All children record their
# PIDs in the fixture. No getprop/daemon/device paths from the live system.
interp=$(command -v sh)
printf '#!%s\necho 1\n' "$interp" > "$d/tools/getprop"
cat > "$d/tools/sleep" <<EOF2
#!$interp
if [ "\$1" = 21600 ]; then echo "\$\$" > '$d/sleeper'; fi
exec '$(command -v sleep)' "\$@"
EOF2
cat > "$mod/bin/charged" <<EOF2
#!$interp
echo "\$\$" > '$d/daemon'
exec '$(command -v sleep)' 21600
EOF2
chmod +x "$d/tools/"* "$mod/bin/charged"
PATH="$d/tools:$PATH" sh "$mod/service.sh" & super=$!
i=0; while [ ! -s "$d/sleeper" ] || [ ! -s "$d/daemon" ]; do
  [ "$i" -lt 100 ] || fail 'service startup'; i=$((i+1)); sleep 0.1
done
PATH="$d/tools:$PATH" sh "$mod/service.sh"  # second supervisor does not own/erase first pid
[ "$(cat "$mod/runtime/service.pid")" = "$super" ] || fail 'supervisor PID ownership'
kill -TERM "$super"; wait "$super" || :; super=
for f in "$d/sleeper" "$d/daemon"; do
  if kill -0 "$(cat "$f")" 2>/dev/null; then fail "orphan child: $f"; fi
done
[ ! -e "$mod/runtime/service.pid" ] || fail 'stale supervisor PID'
# Exercise migration without an installer or changes under /data/adb.
sed "s@^OLD_MOD=.*@OLD_MOD='$d/old'@" "$root/module/customize.sh" > "$d/customize.sh"
install_fixture() (
  cp() {
    if [ "$1" = -f ] && [ "$2" = "$d/old/${fail_copy:-}" ]; then return 1; fi
    command cp "$@"
  }
  # Model the installer UID only inside this isolated subshell.
  id() { [ "$*" = -u ] || return 1; echo "${fixture_uid:-0}"; }
  MODPATH=$d/new
  mkdir -p "$MODPATH"
  cp "$root/module/module.prop" "$root/module/config.conf" "$MODPATH/"
  ui_print() { :; }; getprop() { :; }; set_perm() { :; }; set_perm_recursive() { :; }
  abort() { fail "$*"; }
  . "$d/customize.sh"
)
if grep -qx 'wiredPilot=1' "$root/module/module.prop"; then
  fixture_uid=2000
  if install_fixture > "$d/nonroot.log" 2>&1; then fail 'accepted non-root pilot install'; fi
  grep -Fq 'Wired pilot requires root' "$d/nonroot.log" || fail 'wrong non-root abort reason'
  [ ! -d "$d/new/runtime" ] || fail 'started migration before root check'
  unset fixture_uid
fi
fixture_uid=0
install_fixture; [ -f "$d/new/runtime/fresh-app-defaults" ] || fail 'missing fresh defaults'
grep -qx 'PRED_HORIZON_S=90' "$d/new/config.conf" || fail 'wrong default horizon'
mv "$d/new" "$d/old"
printf 'PRED_HORIZON_S=120\nWALL_IDLE=450\n' > "$d/old/config.conf"
cp "$cache" "$d/old/runtime/cloud-apps.tsv"; cp "$mod/app-rules.conf" "$d/old/"
echo com.example.game > "$d/old/games.list"
mkdir -p "$d/old/runtime/samples"
printf 'row\n' > "$d/old/runtime/samples/current.csv"
echo obsolete > "$d/old/runtime/service.pid"
install_fixture; [ -f "$d/new/runtime/fresh-app-defaults" ] || fail 'lost fresh defaults'
cmp "$d/old/runtime/samples/current.csv" "$d/new/runtime/samples/current.csv"
cmp "$d/old/config.conf" "$d/new/config.conf" || fail 'overwrote existing horizon'
cmp "$d/old/games.list" "$d/new/games.list"
cmp "$cache" "$d/new/runtime/cloud-apps.tsv"; cmp "$mod/app-rules.conf" "$d/new/app-rules.conf"
[ ! -e "$d/new/runtime/service.pid" ] || fail 'copied transient state'
rm -rf "$d/new"; rm "$d/old/runtime/fresh-app-defaults"; install_fixture
[ ! -e "$d/new/runtime/fresh-app-defaults" ] || fail 'legacy upgrade mistaken for clean install'
for fail_copy in config.conf games.list app-rules.conf runtime/cloud-apps.tsv; do
  rm -rf "$d/new"
  if install_fixture > "$d/migration.log" 2>&1; then fail "ignored failed $fail_copy copy"; fi
  grep -Fq "Failed to preserve $fail_copy" "$d/migration.log" || fail "wrong abort reason: $fail_copy"
done
unset fail_copy
rm -rf "$d/new" "$d/old/runtime/samples"
printf 'ts,temp_c,pred_c,wall_c,current_ma,target_ma,soc,state,src,power_mw\n123,42,43,43,500,500,45,thermal,wired,2000\n' > "$d/old/runtime/history.csv"
install_fixture
grep -qx '123,42,43,43,500,500,45,thermal,wired,2000,,,,,,,,,,,' "$d/new/runtime/samples/current.csv" || fail 'legacy samples lost'
echo 'PASS: installer aborts on user data migration failures'
echo 'PASS: app-sync import, retention, ABX (when available), supervisor lifecycle, and upgrades'
