#!/system/bin/sh
# One-shot read-only import. --watch belongs to service.sh and never starts
# the daemon. Source overrides are for unprivileged fixture tests.
set -u
mod=${0%/*}
rt=$mod/runtime
cache=$rt/cloud-apps.tsv
helper=$mod/bin/app-sync-parser
cloud=${CP_SYNC_CLOUD:-/data/system/displayconfig/display_cloud_backup.xml}
rom=${CP_SYNC_ROM_DIR:-/product/etc/displayconfig}
enabled() { [ ! -e "$mod/disable" ] && [ ! -e "$mod/remove" ]; }

case ${1:---once} in
  --watch)
    child=; stopping=0
    trap 'stopping=1; [ -z "$child" ] || kill -TERM "$child" 2>/dev/null' HUP INT TERM
    run_child() {
      "$@" & child=$!
      [ "$stopping" -eq 0 ] || kill -TERM "$child" 2>/dev/null
      wait "$child" 2>/dev/null
      if [ "$stopping" -ne 0 ]; then wait "$child" 2>/dev/null; fi
      child=
    }
    while [ "$stopping" -eq 0 ] && enabled; do
      run_child sh "$0" --once
      [ "$stopping" -eq 0 ] && enabled || break
      run_child sleep 21600  # six hours, no drift-sensitive policy decisions
    done
    exit 0 ;;
  --once) ;;
  *) echo 'Usage: app-sync.sh [--once|--watch]' >&2; exit 2 ;;
esac

enabled || exit 1
umask 077
mkdir -p "$rt" || exit 1
exec 9>"$rt/app-sync.lock" || exit 1
# mksh marks high descriptors close-on-exec. Pass the same open file on stdin.
flock -n 0 <&9 || exit 1
# A single lock owner may clean interrupted work; no stale PID lock after crash.
tmp=$rt/.app-sync-work
rm -rf "$tmp" && mkdir "$tmp" || exit 1
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
old=-
if [ -e "$cache" ]; then old=$cache; fi

from_cloud() {
  [ -f "$cloud" ] && [ -r "$cloud" ] || return 1
  # Work on a bounded snapshot, including the magic bytes used for detection.
  head -c 4194305 "$cloud" > "$tmp/source" || return 1
  [ "$(wc -c < "$tmp/source")" -le 4194304 ] || return 1
  xml=$tmp/source
  case $(od -An -tx1 -N4 "$tmp/source" | tr -d '[:space:]') in
    41425800)
      xml=$tmp/decoded
      # The Android pull parser can report EOF as END_DOCUMENT. Require the
      # serializer's explicit END_DOCUMENT event as well as well-formed XML.
      [ "$(tail -c 1 "$tmp/source" | od -An -tx1 | tr -d '[:space:]')" = 11 ] || return 1
      # Bound the stream, not ART's own file writes. POSIX sh has no pipefail;
      # record converter success separately and reject a clipped result.
      (timeout -k 1 15 abx2xml "$tmp/source" - && : > "$tmp/decoded-ok") |
        head -c 4194305 > "$xml" || return 1
      [ -f "$tmp/decoded-ok" ] || return 1 ;;
  esac
  "$helper" cloud "$xml" "$old" > "$tmp/next"
}
if ! from_cloud; then
  # A corrupt/unreadable cache is not a first install. Never substitute ROM
  # over *any* prior snapshot; don't silently forget tombstones or manual rules.
  [ "$old" = - ] || exit 1
  "$helper" rom "$rom/game_app_category_list_backup.xml" \
    "$rom/rhythmic_app_category_list_backup.xml" > "$tmp/next" || exit 1
fi
enabled && [ -s "$tmp/next" ] || exit 1
if [ "$old" != - ] && cmp -s "$old" "$tmp/next"; then exit 0; fi
mv -f "$tmp/next" "$cache" || exit 1
