#!/system/bin/sh
# On-demand, read-only package discovery for the foreground Android user.
# All temporary/cache files are private to the module; never modify app-rules.conf.
set -eu
umask 077
mod=${0%/*}
packages() {
  pm list packages "$@" --user current 2>/dev/null || cmd package list packages "$@" --user current
}
case ${1:-} in
  packages) packages && printf '.\n' ;;
  labels)
    mkdir -p "$mod/runtime"
    tmp=$(mktemp -d "$mod/runtime/.labels.XXXXXX") || exit 1
    trap 'rm -rf "$tmp"' EXIT
    packages -f > "$tmp/input" || exit 1
    grep -q '^package:/' "$tmp/input" || exit 1
    LC_ALL=C sort -u "$tmp/input" > "$tmp/sorted"
    # Install/update changes the list of APK paths on normal Android installs.
    hash=$(sha256sum "$tmp/sorted") || exit 1
    key="v1:${hash%% *}"
    cache="$mod/runtime/app-labels.cache"
    # Snapshot the cache via a single file descriptor (concurrent refreshes may rename it).
    if [ "${2:-}" != refresh ] && [ -r "$cache" ] && { IFS= read -r old && [ "$old" = "$key" ] && cat; } < "$cache"; then exit 0; fi
    CLASSPATH="$mod/bin/app-labels.jar" app_process /system/bin AppLabels < "$tmp/sorted" > "$tmp/rows" || exit 1
    [ "$(tail -n 1 "$tmp/rows")" = '.' ] || exit 1
    if grep -q '^[^[:space:]]*[[:space:]]' "$tmp/rows"; then
      { printf '%s\n' "$key"; cat "$tmp/rows"; } > "$tmp/cache"
      mv -f "$tmp/cache" "$cache"
    fi
    cat "$tmp/rows" ;;
  *) exit 2 ;;
esac
