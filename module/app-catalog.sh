#!/system/bin/sh
# On-demand, read-only discovery. Never write app rules or send labels off-device.
set -eu
umask 077
mod=${0%/*}
cache="$mod/runtime/app-labels.cache"
packages() {
  pm list packages "$@" --user current 2>/dev/null || cmd package list packages "$@" --user current
}
# Android may reject a module-private file descriptor forwarded to the
# package service. Give it a pipe instead; only our local cat opens the file.
# POSIX sh reports the last pipeline command, so require producer success too.
collect() {
  pattern=$1; shift
  rm -f "$tmp/complete" || return 1
  ("$@" </dev/null 2>/dev/null && : > "$tmp/complete") | cat > "$tmp/input" || return 1
  [ -f "$tmp/complete" ] && grep -q "$pattern" "$tmp/input"
}
collect_packages() {
  prefix=$1; shift
  collect "$prefix" pm list packages "$@" --user current ||
    collect "$prefix" cmd package list packages "$@" --user current
}
# Keep WebUI replies short. A content digest binds every page to one complete
# snapshot, even if another WebUI refreshes the cache between two calls.
serve() {
  if [ "$op" = labels ]; then
    tail -n +2 "$cache"
    return
  fi
  IFS=' ' read -r key digest count < "$cache"
  printf '#index\t%s\t%s\n.\n' "$digest" "$count"
}
run_reader() {
  CLASSPATH="$mod/bin/app-labels.jar" timeout 35 app_process /system/bin AppLabels "$@" \
    < "$tmp/sorted" > "$tmp/rows" 2> "$tmp/errors" || return 1
  [ "$(tail -n 1 "$tmp/rows")" = '.' ] && grep -q '^[a-zA-Z][a-zA-Z0-9_.]*[[:space:]]' "$tmp/rows"
}
op=${1:-}
case "$op" in
  packages) packages && printf '.\n' ;;
  page)
    case ${2:-} in ''|*[!a-f0-9]*) exit 2;; esac
    case ${3:-} in ''|*[!0-9]*) exit 2;; esac
    [ "${#2}" -eq 64 ] && [ "${#3}" -le 6 ] || exit 2
    case "$3" in 0?*) exit 2;; esac
    {
      IFS=' ' read -r key digest count
      [ "$digest" = "$2" ] && [ "$3" -lt "$count" ] || exit 3
      sed -n "$(( $3 + 1 )),$(( $3 + 64 )){ /^\.$/!p; }"
      printf '.\n'
    } < "$cache" ;;
  index|labels)
    mkdir -p "$mod/runtime"
    tmp=$(mktemp -d "$mod/runtime/.labels.XXXXXX") || exit 1
    trap 'rm -rf "$tmp"' EXIT
    # Some managers expose package names but not APK paths.
    collect_packages '^package:/' -f || collect_packages '^package:' || exit 10
    LC_ALL=C sort -u "$tmp/input" > "$tmp/sorted"
    user=$(am get-current-user 2>/dev/null || :)
    case "$user" in ''|*[!0-9]*) user=$(cmd activity get-current-user 2>/dev/null || :);; esac
    case "$user" in ''|*[!0-9]*) user=unknown;; esac
    locale=$(getprop persist.sys.locale 2>/dev/null || :)
    hash=$({ printf '%s\n%s\n' "$user" "$locale"; cat "$tmp/sorted"; } | sha256sum) || exit 1
    wanted="v2:${hash%% *}"
    if [ "$user" != unknown ] && [ "${2:-}" != refresh ] && [ -r "$cache" ] && IFS=' ' read -r key digest count < "$cache" &&
       [ "$key" = "$wanted" ] && [ "$(tail -n 1 "$cache")" = '.' ]; then
      serve; exit 0
    fi
    # If framework initialization aborts inside ART, retry in an independent
    # process with only the APK reader. Do not publish empty or partial output.
    if [ "$user" = unknown ] || ! run_reader --system "$user"; then
      if ! run_reader --apk; then
        if [ "$(tail -n 1 "$tmp/rows")" = '.' ]; then exit 12; fi
        exit 11
      fi
    fi
    digest=$(sha256sum "$tmp/rows") || exit 1
    count=$(wc -l < "$tmp/rows")
    { printf '%s %s %s\n' "$wanted" "${digest%% *}" "$((count - 1))"; cat "$tmp/rows"; } > "$tmp/cache"
    mv -f "$tmp/cache" "$cache"
    serve ;;
  *) exit 2 ;;
esac
