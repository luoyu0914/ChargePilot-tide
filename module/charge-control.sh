#!/system/bin/sh
# Root shortcut for tiles/automation. Ask the daemon; never write sysfs here.
set -eu
case ${1:-toggle} in start|stop|toggle|status) op=${1:-toggle} ;; *) printf 'Usage: %s [toggle|start|stop|status]\n' "$0" >&2; exit 2 ;; esac
mod=${0%/*}
rt=$mod/runtime
unavailable() { printf '%s\n' '当前不能切换充电；请查看 ChargePilot-tide 首页。' >&2; exit 1; }
[ ! -e "$mod/disable" ] && [ ! -e "$mod/remove" ] && [ -r "$rt/status.json" ] || unavailable
# status.json is atomically renamed by charged; read the relevant scalar fields
# from a single snapshot (its telemetry writer emits one key per line).
ts= live= active= plugged= action=
while read -r line; do
  case $line in
    '"ts": '*,) ts=${line#*: }; ts=${ts%,} ;;
    '"running": true,') live=1 ;;
    '"effective_dry_run": false,') active=1 ;;
    '"source": "wired",'|'"source": "wireless",') plugged=1 ;;
    '"manual_charge_action": "start",') action=start ;;
    '"manual_charge_action": "stop",') action=stop ;;
  esac
done < "$rt/status.json"
case $ts in ''|*[!0-9]*) unavailable ;; esac
now=$(date +%s)
[ "$live$active$plugged" = 111 ] && [ -n "$action" ] && [ "$ts" -le "$now" ] && [ "$ts" -ge "$((now - 60))" ] || unavailable
case $op in
  status) printf '%s\n' "$action"; exit 0 ;;
  toggle) ;;
  *) [ "$op" = "$action" ] || { printf '%s\n' '无需重复切换。'; exit 0; } ;;
esac
umask 077
tmp=$(mktemp "$rt/.charge-request.XXXXXX")
trap 'rm -f "$tmp"' EXIT
printf '%s\n' "$action" > "$tmp"
mv -f "$tmp" "$rt/charge.request"
printf '已提交 %s，实际状态以守护进程为准。\n' "$action"
