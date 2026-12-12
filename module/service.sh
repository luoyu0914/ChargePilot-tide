#!/system/bin/sh
MODDIR=${0%/*}
DAEMON="$MODDIR/bin/charged"
SUP_PID="$MODDIR/runtime/service.pid"

mkdir -p "$MODDIR/runtime" || exit 1
exec 9>"$MODDIR/runtime/service.lock" || exit 1
# mksh marks high descriptors close-on-exec. Pass the same open file on stdin.
flock -n 0 <&9 || exit 0
sync_pid= child= stopping=0
stop() {
  stopping=1
  [ -z "$sync_pid" ] || kill -TERM "$sync_pid" 2>/dev/null
  [ -z "$child" ] || kill -TERM "$child" 2>/dev/null
}
cleanup() {
  stop
  [ -z "$child" ] || wait "$child" 2>/dev/null
  [ -z "$sync_pid" ] || wait "$sync_pid" 2>/dev/null
  rm -f "$SUP_PID"
}
trap stop TERM INT HUP
trap cleanup EXIT
echo "$$" > "$SUP_PID" || exit 1
enabled() { [ "$stopping" -eq 0 ] && [ ! -e "$MODDIR/disable" ] && [ ! -e "$MODDIR/remove" ]; }
run_child() {
  "$@" 9>&- & child=$!
  [ "$stopping" -eq 0 ] || kill -TERM "$child" 2>/dev/null
  wait "$child"; rc=$?
  if [ "$stopping" -ne 0 ]; then wait "$child" 2>/dev/null; fi
  child=
  return "$rc"
}

# Wait for boot completion before accessing charging nodes or dumpsys.
WAIT=0
while enabled && [ "$WAIT" -lt 90 ] && [ "$(getprop sys.boot_completed 2>/dev/null)" != 1 ]; do
  run_child sleep 2
  WAIT=$((WAIT + 2))
done
enabled || exit 0
chmod 755 "$DAEMON" 2>/dev/null
sh "$MODDIR/app-sync.sh" --watch 9>&- & sync_pid=$!
# Only auto-restart charged on an unexpected crash (RC > 1). The import
# worker survives these retries, not supervisor termination/disable/remove.
while enabled; do
  run_child "$DAEMON" --moddir "$MODDIR"; RC=$?
  enabled && [ "$RC" -gt 1 ] || break
  run_child sleep 5
done
