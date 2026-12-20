#!/system/bin/sh
# End-to-end mock sysfs closed-loop integration test for ChargePilot daemon (charged)
set -eu

DAEMON_BIN="${1:?Usage: mock_loop_test.sh <path-to-charged-host-bin>}"
SCRIPT_DIR=$(cd "$(dirname "$0")/.." && pwd)

WORKDIR=$(mktemp -d "${TMPDIR:-/tmp}/cp_loop_XXXXXX")
cleanup() {
  if [ -n "${DPID:-}" ] && kill -0 "$DPID" 2>/dev/null; then
    kill -CONT "$DPID" 2>/dev/null || true
    kill -TERM "$DPID" 2>/dev/null || true
    wait "$DPID" 2>/dev/null || true
  fi
  rm -rf "$WORKDIR"
}
trap cleanup EXIT

MODDIR="$WORKDIR/mod"
SYSROOT="$WORKDIR/sysfs"

mkdir -p "$SYSROOT/proc/sys/kernel/random"
printf '%s\n' 00000000-0000-0000-0000-000000000001 > "$SYSROOT/proc/sys/kernel/random/boot_id"
mkdir -p "$MODDIR/profiles" "$MODDIR/runtime"
mkdir -p "$SYSROOT/sys/class/power_supply/battery"
mkdir -p "$SYSROOT/sys/class/power_supply/usb"
mkdir -p "$SYSROOT/sys/class/power_supply/wireless"
mkdir -p "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal"

cp "$SCRIPT_DIR/module/profiles/warsaw.conf" "$MODDIR/profiles/warsaw.conf"
cp "$SCRIPT_DIR/module/games.list" "$MODDIR/games.list"

cat << 'EOF' > "$MODDIR/config.conf"
DRY_RUN=0
CHARGE_MODE=thermal
POLL_SEC=1
UNPLUG_POLL_SEC=3
WALL_IDLE=430
WALL_SCREEN_ON=400
BAND=10
PRED_HORIZON_S=45
HARD_CUTOFF_TEMP=470
MAX_MA_WIRED=12000
MAX_MA_SCREEN_ON=6000
MAX_MA_WIRELESS=5000
MIN_SAFE_MA=1000
CC_MA=6000
CC_BYPASS_THERMAL_WALL=0
BYPASS_MANUAL=0
BYPASS_AUTO_GAME=1
GAME_BYPASS_GRACE=1
GAME_BYPASS_GRACE_SEC=8
BYPASS_LOW_SOC_GUARD=1
BYPASS_MIN_SOC=20
BYPASS_PSEUDO_MA=1200
SOC_LIMIT_ENABLE=0
SOC_MAX=80
SOC_MIN=70
SOC_PREFER_BYPASS=1
SOC_MIN_HOLD_SEC=10
NIGHT_ENABLE=0
EOF

# Initialize mock warsaw sysfs
echo "warsaw" > "$SYSROOT/mock_device"
touch "$SYSROOT/mock_micharge_present"
echo "idle" > "$SYSROOT/mock_screen"
echo "" > "$SYSROOT/mock_fg_pkg"
echo "720" > "$SYSROOT/mock_local_min"

echo "1" > "$SYSROOT/sys/class/power_supply/usb/online"
echo "PD_PPS" > "$SYSROOT/sys/class/power_supply/usb/real_type"
echo "0" > "$SYSROOT/sys/class/power_supply/wireless/online"
echo "Charging" > "$SYSROOT/sys/class/power_supply/battery/status"
echo "340" > "$SYSROOT/sys/class/power_supply/battery/temp"
echo "55" > "$SYSROOT/sys/class/power_supply/battery/capacity"
echo "4100000" > "$SYSROOT/sys/class/power_supply/battery/voltage_now"
echo "-7200000" > "$SYSROOT/sys/class/power_supply/battery/current_now"
echo "15600000" > "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr"
echo "5000000" > "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wireless_chg_curr"

# Same codename, wrong model: neither MCA nor Binder discovery permits writes.
CP_MODEL_NAME=OtherModel "$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
grep -Fq '"unverified_device": true' "$MODDIR/runtime/status.json"
grep -Fq '"effective_dry_run": true' "$MODDIR/runtime/status.json"
[ ! -e "$SYSROOT/mock_micharge.log" ]
[ "$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")" = 15600000 ]
export CP_MODEL_NAME=M332BF
echo "=== [1/6] Launch daemon against mock warsaw sysfs ==="
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" &
DPID=$!
sleep 2

STATUS="$MODDIR/runtime/status.json"
[ -f "$STATUS" ] || { echo "FAIL: status.json not created"; exit 1; }
grep -q '"backend": "profile:warsaw"' "$STATUS" || { echo "FAIL: warsaw profile not matched"; cat "$STATUS"; exit 1; }
grep -q '"effective_dry_run": false' "$STATUS" || { echo "FAIL: unexpected dry_run"; exit 1; }
grep -q '"state": "thermal"' "$STATUS" || { echo "FAIL: expected thermal state"; exit 1; }
[ "$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")" = "12000000" ] || {
  echo "FAIL: expected 12000000 uA initial wired limit, got $(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")"
  exit 1
}

# Exercise runtime-only session overrides without depending on the WebUI or
# status fields beyond the standard control output.
SESSION_REQUEST="$MODDIR/runtime/session.request"
grep -Fq '"global_wired_ma": 12000' "$STATUS"
grep -Fq '"hal_wired_max_ma": 22000' "$STATUS"
grep -Fq '"limit_result": "ok"' "$STATUS"
grep -Fq '"pred_horizon_s": 45' "$STATUS"
grep -Fq '"control_temp_c": 34.00' "$STATUS"
grep -Eq '\[POLICY\].*horizon=45 .*control=34.00' "$MODDIR/runtime/daemon.log"
WIRED_NODE="$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr"
USB_ONLINE="$SYSROOT/sys/class/power_supply/usb/online"
session_request() {
  printf '%s\n' "$@" > "$SESSION_REQUEST.tmp"
  mv -f "$SESSION_REQUEST.tmp" "$SESSION_REQUEST"
  for _ in 1 2 3 4 5; do
    [ ! -e "$SESSION_REQUEST" ] && [ ! -e "${SESSION_REQUEST%.request}.processing" ] && return 0
    sleep 1
  done
  echo 'FAIL: session request was not consumed'; return 1
}
wait_wired() {
  for _ in 1 2 3 4 5; do
    [ "$(cat "$WIRED_NODE")" = "$1" ] && return 0
    sleep 1
  done
  echo "FAIL: wired limit expected $1, got $(cat "$WIRED_NODE")"; return 1
}

# Cross midnight without unplugging. Readback comes from the next poll.
printf '%s\n' NIGHT_ENABLE=1 NIGHT_START=22:30:00 NIGHT_END=06:20:00 NIGHT_MAX_MA=1800 >> "$MODDIR/config.conf"
printf '1350\n' > "$SYSROOT/mock_local_min"
wait_wired 1800000
for _ in 1 2 3 4 5; do
  grep -Fq '"wired_readback": 1800000' "$STATUS" && break
  sleep 1
done
grep -Fq '"wired_readback": 1800000' "$STATUS"
grep -Fq '"state": "night_cap"' "$STATUS"
grep -Fq '"night_local_min": 1350' "$STATUS"
grep -Fq '"night_in_window": true' "$STATUS"
printf '0\n' > "$SYSROOT/mock_local_min"
for _ in 1 2 3 4 5; do
  grep -Fq '"night_local_min": 0,' "$STATUS" && break
  sleep 1
done
grep -Fq '"night_local_min": 0,' "$STATUS"
grep -Fq '"target_ma": 1800' "$STATUS"
printf '380\n' > "$SYSROOT/mock_local_min"
wait_wired 12000000
grep -Fq '"night_in_window": false' "$STATUS"
printf '720\n' > "$SYSROOT/mock_local_min"
printf 'NIGHT_ENABLE=0\n' >> "$MODDIR/config.conf"
echo 'PASS: night cap, next-poll readback, midnight and exact end on a live mock channel'

session_request amp_ma=500
wait_wired 500000
grep -Fq '"target_ma": 500,' "$STATUS"
echo "PASS: 500 mA session cap reaches mock wired node as 500000 uA"

for _ in 1 2 3 4 5 6; do
  grep -Fq '"limit_mismatch_samples": 3' "$STATUS" && break
  sleep 1
done
grep -Fq '"limit_mismatch_samples": 3' "$STATUS"
python3 -c 'import json, sys; s=json.load(open(sys.argv[1])); assert s["limit_mismatch_samples"] == 3 and s["limit_writable"] and s["limit_command"] == "unchanged" and s["limit_check"] == "match" and s["limit_effect"] == "divergent"' "$STATUS"
[ "$(cat "$WIRED_NODE")" = 500000 ]
session_request amp_ma=3000 wall_deci=410 mode=cc bypass=1
wait_wired 3000000
grep -Fq '"limit_mismatch_samples": 0' "$STATUS"
echo 'PASS: three distinct mismatched samples warn without policy changes; bypass clears evidence'
session_request amp_ma=5000 amp_ma=6000
wait_wired 3000000
session_request amp_ma=5000 wall_deci=521
wait_wired 3000000
session_request amp_ma=3500
wait_wired 3500000
grep -Fq '"session_wall_deci": -1' "$STATUS"
grep -Fq '"session_mode": -1' "$STATUS"
grep -Fq '"session_bypass": -1' "$STATUS"
printf 'Discharging\n' > "$SYSROOT/sys/class/power_supply/battery/status"
printf '0\n' > "$USB_ONLINE"
wait_wired 15600000
printf '1\n' > "$USB_ONLINE"
printf 'Charging\n' > "$SYSROOT/sys/class/power_supply/battery/status"
wait_wired 3500000
printf 'Discharging\n' > "$SYSROOT/sys/class/power_supply/battery/status"
printf '0\n' > "$USB_ONLINE"
wait_wired 15600000
session_request amp_ma=2500
sleep 11
printf '1\n' > "$USB_ONLINE"
printf 'Charging\n' > "$SYSROOT/sys/class/power_supply/battery/status"
wait_wired 12000000
session_request amp_ma=4000
wait_wired 4000000
session_request clear
wait_wired 12000000

# Exercise the same one-shot IPC used by the home button, not real sysfs.
cp "$SCRIPT_DIR/module/charge-control.sh" "$MODDIR/charge-control.sh"
for action in stop start; do
  [ "$(sh "$MODDIR/charge-control.sh" status)" = "$action" ]
  sh "$MODDIR/charge-control.sh" toggle
  case "$action" in
    stop) next=start; applied=true ;;
    start) next=stop; applied=false ;;
  esac
  for attempt in 1 2 3 4 5; do
    grep -q "\"manual_charge_action\": \"$next\"" "$STATUS" && break
    sleep 1
  done
  grep -q "\"manual_charge_action\": \"$next\"" "$STATUS"
  grep -q "\"applied_stop\": $applied" "$STATUS"
  if [ "$action" = stop ]; then
    # Missing temperature is not a new charging session. Wait for both the
    # failed read and a fresh successful sample, not the cached status file.
    TEMP_NODE="$SYSROOT/sys/class/power_supply/battery/temp"
    mv "$TEMP_NODE" "$TEMP_NODE.saved"
    for i in 1 2 3 4 5; do
      grep -q 'sensor read failed' "$MODDIR/runtime/daemon.log" && grep -Fq '"control_temp_c": null' "$STATUS" && break
      sleep 1
    done
    grep -q 'sensor read failed' "$MODDIR/runtime/daemon.log"
    grep -Fq '"control_temp_c": null' "$STATUS"
    printf '341\n' > "$TEMP_NODE"
    for i in 1 2 3 4 5; do
      grep -q '"temp_c": 34.1,' "$STATUS" && break
      sleep 1
    done
    grep -q '"temp_c": 34.1,' "$STATUS"
    grep -q '"state": "manual_stop"' "$STATUS"
    grep -q '"applied_stop": true' "$STATUS"
  fi
done

# Exercise complete cloud -> category -> app -> protected engine -> mock HAL path.
# Do not install or touch real charging controls.
wait_for_profile_status() {
  for try in 1 2 3 4 5 6; do grep -Fq "$1" "$STATUS" && return 0; sleep 1; done
  cat "$STATUS"; return 1
}
printf '%s\n' 'com.example.nav read active' > "$MODDIR/runtime/cloud-apps.tsv"
printf '%s\n' 'category read MODE cc' 'category read CC_MA 2400' 'app com.example.nav WALL 385' \
  'app com.example.nav KEEP_LOCKED 1' > "$MODDIR/app-rules.conf"
echo interactive > "$SYSROOT/mock_screen"; echo com.example.nav > "$SYSROOT/mock_fg_pkg"
wait_for_profile_status '"profile_category": "read"'
grep -Fq '"active_wall_c": 38.5' "$STATUS"; grep -Fq '"target_ma": 2400' "$STATUS"
session_request amp_ma=3000 wall_deci=420
wait_wired 3000000
wait_for_profile_status '"active_wall_c": 42.0'
grep -Fq '"session_mode": -1' "$STATUS"
grep -Fq '"session_bypass": -1' "$STATUS"
session_request clear
wait_wired 2400000
echo idle > "$SYSROOT/mock_screen"
wait_for_profile_status '"profile_retained": true'
# A manual stop must preempt the locked profile.
sh "$MODDIR/charge-control.sh" stop
wait_for_profile_status '"state": "manual_stop"'
sh "$MODDIR/charge-control.sh" start
wait_for_profile_status '"state": "cc"'
echo interactive > "$SYSROOT/mock_screen"; echo other.app > "$SYSROOT/mock_fg_pkg"
wait_for_profile_status '"profile_pkg": ""'
echo idle > "$SYSROOT/mock_screen"
wait_for_profile_status '"screen": "idle"'

# Simulate a node disappearing after probe, without touching any real sysfs path.
mv "$WIRED_NODE" "$WIRED_NODE.saved"; mkdir "$WIRED_NODE"
wait_for_profile_status '"limit_result": "failed"'
rmdir "$WIRED_NODE"; mv "$WIRED_NODE.saved" "$WIRED_NODE"
wait_for_profile_status '"limit_result": "ok"'

echo "=== [2/6] Simulate temperature rise above wall (44.8C) -> thermal clamping ==="
echo "448" > "$SYSROOT/sys/class/power_supply/battery/temp"
sleep 2
CLAMPED=$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")
[ "$CLAMPED" -lt 12000000 ] || { echo "FAIL: wired_chg_curr did not clamp on 44.8C (val=$CLAMPED)"; exit 1; }
echo "  clamped wired_chg_curr=$CLAMPED uA"

# Atomic changes: a truncate + write can briefly look like a third (empty) app.
set_focus() {
  printf '%s\n' "$1" > "$SYSROOT/mock_fg_pkg.next"
  mv -f "$SYSROOT/mock_fg_pkg.next" "$SYSROOT/mock_fg_pkg"
}
echo "=== [3/6] Simulate foreground game match -> bypass active ==="
echo "360" > "$SYSROOT/sys/class/power_supply/battery/temp"
echo "interactive" > "$SYSROOT/mock_screen"
set_focus com.miHoYo.Yuanshen
wait_for_profile_status '"reason": "game_bypass:'
grep -q '"state": "bypass_active"' "$STATUS" || { echo "FAIL: game bypass did not activate"; cat "$STATUS"; exit 1; }
grep -Fq '"bypass_result": "enable_ok"' "$STATUS"
grep -Fq '"bypass_check": "unavailable"' "$STATUS"
grep -Eq '\[POLICY\].*step=-[1-9]' "$MODDIR/runtime/daemon.log"
if grep -Eq '\[POLICY\].*com\.' "$MODDIR/runtime/daemon.log"; then
  echo "FAIL: policy event leaked package"; exit 1
fi
grep -q 'tx=41 val=1' "$SYSROOT/mock_micharge.log" || { echo "FAIL: IMiCharge bypass call missing"; exit 1; }
[ "$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")" = "1200000" ] || {
  echo "FAIL: expected pseudo-bypass limit 1200000 uA"
  exit 1
}

# A short round trip must not produce even one off/on call. Switching
# between non-game apps must not reset the real monotonic deadline.
set_focus com.example.chat
wait_for_profile_status '"reason": "game_bypass_grace"'
grep -Fq '"applied_bypass": true' "$STATUS"
grep -Fq '"profile_pkg": ""' "$STATUS"
set_focus com.miHoYo.Yuanshen
wait_for_profile_status '"reason": "game_bypass:'
grep -Fq '"game_grace_sec": 0' "$STATUS"
[ "$(grep -c 'tx=41' "$SYSROOT/mock_micharge.log")" -eq 1 ]
set_focus com.example.chat
wait_for_profile_status '"reason": "game_bypass_grace"'
set_focus com.example.nav
wait_for_profile_status '"profile_category": "read"'
grep -Fq '"applied_bypass": true' "$STATUS"
grep -Fq '"game_grace_duration_s": 8' "$STATUS"
grep -Eq '"game_grace_sec": [1-8],' "$STATUS"
for i in $(seq 1 12); do
  grep -Fq '"game_grace_sec": 0' "$STATUS" && break
  sleep 1
done
grep -Fq '"applied_bypass": false' "$STATUS"
grep -Fq '"target_ma": 2400' "$STATUS"
[ "$(grep -c 'tx=41 val=0' "$SYSROOT/mock_micharge.log")" -eq 1 ]
set_focus com.miHoYo.Yuanshen
wait_for_profile_status '"reason": "game_bypass:'
set_focus com.example.chat
wait_for_profile_status '"reason": "game_bypass_grace"'
sed -i 's/^GAME_BYPASS_GRACE_SEC=8/GAME_BYPASS_GRACE_SEC=37/' "$MODDIR/config.conf"
wait_for_profile_status '"game_grace_duration_s": 37'
grep -Fq '"applied_bypass": false' "$STATUS"
set_focus com.miHoYo.Yuanshen
wait_for_profile_status '"reason": "game_bypass:'
set_focus com.example.chat
wait_for_profile_status '"reason": "game_bypass_grace"'
grep -Eq '"game_grace_sec": 3[0-7],' "$STATUS"
sed -i 's/^GAME_BYPASS_GRACE=1/GAME_BYPASS_GRACE=0/' "$MODDIR/config.conf"
wait_for_profile_status '"applied_bypass": false'
set_focus com.miHoYo.Yuanshen
wait_for_profile_status '"reason": "game_bypass:'
echo "PASS: game bypass round trip, custom duration, live changes, expiry, foreground policy restore and live opt-out"

echo "=== [4/6] Hot-reload SOC_LIMIT_ENABLE=1 at SOC=85 -> SOC stop hold ==="
sed -i 's/^SOC_LIMIT_ENABLE=0/SOC_LIMIT_ENABLE=1/' "$MODDIR/config.conf"
echo "85" > "$SYSROOT/sys/class/power_supply/battery/capacity"
sleep 2
grep -q '"state": "soc_limit_stop"' "$STATUS" || { echo "FAIL: SOC limit did not preempt bypass"; cat "$STATUS"; exit 1; }
grep -q 'tx=42 val=1' "$SYSROOT/mock_micharge.log" || { echo "FAIL: IMiCharge stop call missing"; exit 1; }

echo "=== [5/6] Simulate unplug -> automatic restoration ==="
echo "0" > "$SYSROOT/sys/class/power_supply/usb/online"
echo "Discharging" > "$SYSROOT/sys/class/power_supply/battery/status"
sleep 2
RESTORED_UNPLUG=$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")
[ "$RESTORED_UNPLUG" = "15600000" ] || { echo "FAIL: unplug did not restore 15600000 (got $RESTORED_UNPLUG)"; exit 1; }
grep -q 'tx=42 val=0' "$SYSROOT/mock_micharge.log" || { echo "FAIL: unplug did not resume charge stop"; exit 1; }

# A source-only tick skips history and status writes, but still discards
# invalid offline requests. The next plug must not inherit that request.
wait_for_profile_status '"state": "unplugged"'
cp "$STATUS" "$WORKDIR/idle.json"
cp "$MODDIR/runtime/history.csv" "$WORKDIR/idle.csv"
session_request amp_ma=2500
cmp "$STATUS" "$WORKDIR/idle.json"
cmp "$MODDIR/runtime/history.csv" "$WORKDIR/idle.csv"
echo "PASS: idle checks consume requests without rewriting telemetry"

echo "=== [6/7] Hot-switch DRY_RUN=1 -> immediate OEM restoration ==="
sed -i 's/^SOC_LIMIT_ENABLE=1/SOC_LIMIT_ENABLE=0/' "$MODDIR/config.conf"
echo "" > "$SYSROOT/mock_fg_pkg"
echo "idle" > "$SYSROOT/mock_screen"
echo "50" > "$SYSROOT/sys/class/power_supply/battery/capacity"
echo "1" > "$SYSROOT/sys/class/power_supply/usb/online"
echo "Charging" > "$SYSROOT/sys/class/power_supply/battery/status"
sleep 4
[ "$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")" = "12000000" ] || {
  echo "FAIL: did not re-apply wired limit after replug"
  exit 1
}
session_request amp_ma=4000
wait_wired 4000000
sed -i 's/^DRY_RUN=0/DRY_RUN=1/' "$MODDIR/config.conf"
sleep 2
RESTORED_DRY=$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")
[ "$RESTORED_DRY" = "15600000" ] || { echo "FAIL: DRY_RUN=1 did not restore 15600000 (got $RESTORED_DRY)"; exit 1; }
grep -q '"effective_dry_run": true' "$STATUS" || { echo "FAIL: status.json did not reflect DRY_RUN=1"; exit 1; }

grep -Fq '"session_active": false' "$STATUS"
session_request amp_ma=5000
if sh "$MODDIR/charge-control.sh" toggle || [ -e "$MODDIR/runtime/charge.request" ]; then
  printf '%s\n' 'FAIL: shortcut accepted in dry-run mode'; exit 1
fi

echo "=== [7/7] Re-enable active mode & send SIGTERM -> graceful exit and OEM restoration ==="
sed -i 's/^DRY_RUN=1/DRY_RUN=0/' "$MODDIR/config.conf"
sleep 2
[ "$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")" = "12000000" ] || {
  echo "FAIL: did not re-apply wired limit after leaving Dry-Run"
  exit 1
}
kill -TERM "$DPID"
wait "$DPID" || true
DPID=""

RESTORED_EXIT=$(cat "$SYSROOT/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr")
[ "$RESTORED_EXIT" = "15600000" ] || { echo "FAIL: SIGTERM did not restore 15600000 (got $RESTORED_EXIT)"; exit 1; }
grep -q '"running": false' "$STATUS" || { echo "FAIL: status.json did not mark running=false"; exit 1; }

# Startup discards requests from a prior process instead of replaying them.
printf 'amp_ma=3000\n' > "$SESSION_REQUEST"
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
[ ! -e "$SESSION_REQUEST" ]
grep -Fq '"session_active": false' "$STATUS"
grep -Fq '"target_ma": 12000' "$STATUS"

# Only the isolated mock child is terminated. Observation must not replay a lease.
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" &
DPID=$!
wait_wired 12000000
kill -KILL "$DPID"; wait "$DPID" 2>/dev/null || :; DPID=""
LEASE="$MODDIR/runtime/limit-wired.lease"
[ -s "$LEASE" ]
cp -p "$LEASE" "$WORKDIR/saved.lease"
printf 'invalid' > "$LEASE"
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
grep -Fq '"restore_pending": true' "$STATUS"
[ "$(cat "$WIRED_NODE")" = 12000000 ] && [ "$(cat "$LEASE")" = invalid ] || exit 1
cp -p "$WORKDIR/saved.lease" "$LEASE"
CP_MODEL_NAME=OtherModel "$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
grep -Fq '"restore_pending": true' "$STATUS"
[ "$(cat "$WIRED_NODE")" = 12000000 ] && [ -s "$LEASE" ] || exit 1
echo 'PASS: damaged records and unmatched profiles cannot authorize recovery'
sed -i 's/^DRY_RUN=0/DRY_RUN=1/' "$MODDIR/config.conf"
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
[ -s "$LEASE" ] && [ "$(cat "$WIRED_NODE")" = 12000000 ] || exit 1
grep -Fq '"restore_pending": true' "$STATUS"
sed -i 's/^DRY_RUN=1/DRY_RUN=0/' "$MODDIR/config.conf"
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
[ ! -e "$LEASE" ] && [ "$(cat "$WIRED_NODE")" = 15600000 ] || exit 1
echo 'PASS: killed mock daemon retains baseline through dry restart and same-boot recovery'

cp -p "$WORKDIR/saved.lease" "$LEASE"
printf '2800000\n' > "$WIRED_NODE"
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
grep -Fq '"restore_yielded": true' "$STATUS"
[ "$(cat "$WIRED_NODE")" = 2800000 ] && [ ! -e "$LEASE" ] || exit 1
cp -p "$WORKDIR/saved.lease" "$LEASE"
printf '12000000\n' > "$WIRED_NODE"
printf '%s\n' 00000000-0000-0000-0000-000000000002 > "$SYSROOT/proc/sys/kernel/random/boot_id"
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
[ "$(cat "$WIRED_NODE")" = 12000000 ] && [ ! -e "$LEASE" ] || exit 1
printf '15600000\n' > "$WIRED_NODE"
echo 'PASS: external takeover and changed boot prevent baseline replay'

# A killed Binder stop cannot be queried. Never replay or raise its limit.
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" &
DPID=$!
wait_wired 12000000
printf 'stop\n' > "$MODDIR/runtime/charge.request"
wait_for_profile_status '"applied_stop": true'
kill -KILL "$DPID"; wait "$DPID" 2>/dev/null || :; DPID=""
cp "$SYSROOT/mock_micharge.log" "$WORKDIR/commands"
held=$(cat "$WIRED_NODE")
for attempt in 1 2; do
  "$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
  grep -Fq '"stop_unconfirmed": true' "$STATUS"
  grep -Fq '"reason": "hal_switch_unconfirmed"' "$STATUS"
  [ "$(cat "$WIRED_NODE")" = "$held" ]
  cmp "$WORKDIR/commands" "$SYSROOT/mock_micharge.log"
done
printf '%s\n' 00000000-0000-0000-0000-000000000003 > "$SYSROOT/proc/sys/kernel/random/boot_id"
printf '15600000\n' > "$WIRED_NODE"
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" --once
[ ! -e "$MODDIR/runtime/switch-stop.guard" ]
cmp "$WORKDIR/commands" "$SYSROOT/mock_micharge.log"
echo 'PASS: interrupted Binder stop blocks replay and limit release through two restarts; new boot expires marker'

# A failed release must pause policy writes, preserve the old path across an
# override change and stay read-only until observation mode is disabled.
NEXT_NODE="$SYSROOT/sys/class/power_supply/battery/second_limit"
printf '7200\n' > "$NEXT_NODE"
"$DAEMON_BIN" --moddir "$MODDIR" --sysfs-root "$SYSROOT" &
DPID=$!
wait_wired 12000000
mv "$WIRED_NODE" "$WIRED_NODE.saved"; mkdir "$WIRED_NODE"
printf '%s\n' DRY_RUN=1 POLL_SEC=1 HAL_OVERRIDE_ENABLE=1 HAL_WIRED_UNIT=mA \
  HAL_WIRED_NODE=/sys/class/power_supply/battery/second_limit > "$MODDIR/config.next"
mv "$MODDIR/config.next" "$MODDIR/config.conf"
wait_for_profile_status '"restore_pending": true'
grep -Fq '"effective_dry_run": true' "$STATUS"
rmdir "$WIRED_NODE"; mv "$WIRED_NODE.saved" "$WIRED_NODE"
touch "$MODDIR/runtime/reprobe.trigger"
sleep 2
[ "$(cat "$WIRED_NODE")" = 12000000 ] && [ "$(cat "$NEXT_NODE")" = 7200 ] || exit 1
sed -i 's/^DRY_RUN=1/DRY_RUN=0/' "$MODDIR/config.conf"
wait_for_profile_status '"backend": "override"'
wait_wired 15600000
grep -Fq '"restore_pending": false' "$STATUS"
[ "$(cat "$NEXT_NODE")" = 12000 ]
# Simulate an external takeover atomically with respect to the next poll.
kill -STOP "$DPID"
printf '3100\n' > "$NEXT_NODE"
touch "$MODDIR/runtime/reprobe.trigger"
kill -CONT "$DPID"
wait_for_profile_status '"restore_yielded": true'
sleep 2
grep -Fq '"effective_dry_run": true' "$STATUS"
[ "$(cat "$NEXT_NODE")" = 3100 ]
touch "$MODDIR/runtime/reprobe.trigger"
wait_for_profile_status '"restore_yielded": false'
[ "$(cat "$NEXT_NODE")" = 12000 ]
echo 'PASS: takeover blocks same-cycle and later policy writes until a second explicit probe'
mv "$NEXT_NODE" "$NEXT_NODE.saved"; mkdir "$NEXT_NODE"
kill -TERM "$DPID"; wait "$DPID"; DPID=""
grep -Fq '"reason": "hal_restore_pending"' "$STATUS"
grep -Fq '"running": false' "$STATUS"
mkdir -p "$WORKDIR/uninstall/runtime"
cp "$SCRIPT_DIR/module/uninstall.sh" "$WORKDIR/uninstall/"
cp "$STATUS" "$WORKDIR/uninstall/runtime/status.json"
if sh "$WORKDIR/uninstall/uninstall.sh" 2>"$WORKDIR/warn"; then exit 1; fi
grep -q 'HAL restore pending' "$WORKDIR/warn"
[ -f "$WORKDIR/uninstall/runtime/status.json" ]
echo 'PASS: pending release blocks reprobe in observation, restores old path, reports incomplete shutdown'

# Verify auto-degrade to Dry-Run on unknown readonly device
RO_SYS="$WORKDIR/ro_sysfs"
RO_MOD="$WORKDIR/ro_mod"
mkdir -p "$RO_SYS/sys/class/power_supply/battery" "$RO_SYS/sys/class/power_supply/usb" "$RO_SYS/sys/class/power_supply/wireless" "$RO_MOD/runtime"
echo "unknown_phone" > "$RO_SYS/mock_device"
echo "1" > "$RO_SYS/sys/class/power_supply/usb/online"
echo "0" > "$RO_SYS/sys/class/power_supply/wireless/online"
echo "Charging" > "$RO_SYS/sys/class/power_supply/battery/status"
echo "330" > "$RO_SYS/sys/class/power_supply/battery/temp"
echo "60" > "$RO_SYS/sys/class/power_supply/battery/capacity"
echo "4000000" > "$RO_SYS/sys/class/power_supply/battery/voltage_now"
echo "2000000" > "$RO_SYS/sys/class/power_supply/battery/current_now"

"$DAEMON_BIN" --moddir "$RO_MOD" --sysfs-root "$RO_SYS" --once
grep -q '"auto_dry_run": true' "$RO_MOD/runtime/status.json" || { echo "FAIL: readonly backend did not auto-degrade to Dry-Run"; exit 1; }

# A writable generic interface is not authorization to control hardware.
BAT="$RO_SYS/sys/class/power_supply/battery"
printf '3\n' > "$BAT/charge_control_limit"
"$DAEMON_BIN" --moddir "$RO_MOD" --sysfs-root "$RO_SYS" --probe-only > "$RO_MOD/probe.json"
grep -Fq '"wired_curr": false' "$RO_MOD/probe.json"
printf '9500000\n' > "$BAT/constant_charge_current_max"
printf '1\n' > "$BAT/charging_enabled"
printf '%s\n' DRY_RUN=0 POLL_SEC=1 CHARGE_MODE=cc CC_MA=2300 > "$RO_MOD/config.conf"
"$DAEMON_BIN" --moddir "$RO_MOD" --sysfs-root "$RO_SYS" &
DPID=$!
STATUS="$RO_MOD/runtime/status.json"
for i in 1 2 3 4 5; do grep -Fq '"unverified_device": true' "$STATUS" && break; sleep 1; done
grep -Fq '"running": true' "$STATUS"
grep -Fq '"unverified_device": true' "$STATUS"
grep -Fq '"effective_dry_run": true' "$STATUS"
grep -Fq '"wired_curr": true' "$STATUS"
grep -Fq '"manual_charge_action": "unavailable"' "$STATUS"
printf 'stop\n' > "$RO_MOD/runtime/charge.request"
touch "$RO_MOD/runtime/reprobe.trigger"
for i in 1 2 3 4 5; do [ ! -f "$RO_MOD/runtime/charge.request" ] && break; sleep 1; done
[ ! -f "$RO_MOD/runtime/charge.request" ] && [ ! -f "$RO_MOD/runtime/reprobe.trigger" ] || exit 1
grep -Fq '"effective_dry_run": true' "$STATUS"
[ "$(cat "$BAT/constant_charge_current_max")" = 9500000 ]
[ "$(cat "$BAT/charging_enabled")" = 1 ]
kill -TERM "$DPID"; wait "$DPID"; DPID=
[ "$(cat "$BAT/charge_control_limit")" = 3 ]
echo 'PASS: unverified writable interfaces stay read-only across a reprobe and stop request'

mkdir -p "$RO_SYS/proc/sys/kernel/random"
cp "$SYSROOT/proc/sys/kernel/random/boot_id" "$RO_SYS/proc/sys/kernel/random/boot_id"
# Probe a writable true-bypass node, then fail an actual write after probe.
BYPASS_NODE="$RO_SYS/sys/class/power_supply/battery/test_bypass"
printf '0\n' > "$BYPASS_NODE"
printf '%s\n' DRY_RUN=0 POLL_SEC=1 BYPASS_TEMP_ENABLE=1 HAL_OVERRIDE_ENABLE=1 HAL_STOP_IS_BYPASS=1 HAL_STOP_ON_VAL=1 HAL_STOP_OFF_VAL=0 HAL_STOP_NODE=/sys/class/power_supply/battery/test_bypass > "$RO_MOD/config.conf"
"$DAEMON_BIN" --moddir "$RO_MOD" --sysfs-root "$RO_SYS" &
DPID=$!
STATUS="$RO_MOD/runtime/status.json"
wait_status() {
  for i in 1 2 3 4 5 6; do grep -Fq "$1" "$STATUS" && return 0; sleep 1; done
  return 1
}
wait_status '"true_bypass": true'
SESSION_REQUEST="$RO_MOD/runtime/session.request"
session_request bypass=1
wait_status '"reason": "session_true_bypass"'
[ "$(cat "$BYPASS_NODE")" = 1 ]
kill -KILL "$DPID"; wait "$DPID" 2>/dev/null || :; DPID=""
GUARD="$RO_MOD/runtime/switch-bypass.guard"
[ -s "$GUARD" ]
"$DAEMON_BIN" --moddir "$RO_MOD" --sysfs-root "$RO_SYS" &
DPID=$!
wait_status '"bypass_unconfirmed": true'
grep -Fq '"effective_dry_run": true' "$STATUS"
[ "$(cat "$BYPASS_NODE")" = 1 ]
mv "$BYPASS_NODE" "$BYPASS_NODE.saved"
printf '0\n' > "$BYPASS_NODE"
touch "$RO_MOD/runtime/reprobe.trigger"
sleep 2
[ ! -f "$RO_MOD/runtime/reprobe.trigger" ] && [ -s "$GUARD" ] || exit 1
grep -Fq '"bypass_unconfirmed": true' "$STATUS"
mv "$BYPASS_NODE.saved" "$BYPASS_NODE"
printf '0\n' > "$BYPASS_NODE"
touch "$RO_MOD/runtime/reprobe.trigger"
wait_status '"bypass_unconfirmed": false'
[ ! -e "$GUARD" ]
echo 'PASS: interrupted bypass only clears on matching node and verified off value'
session_request bypass=1
wait_status '"applied_bypass": true'
grep -Fq '"bypass_check": "match"' "$STATUS"
session_request bypass=0
wait_status '"applied_bypass": false'
[ "$(cat "$BYPASS_NODE")" = 0 ]
rm "$BYPASS_NODE"; mkdir "$BYPASS_NODE"
printf '425\n' > "$RO_SYS/sys/class/power_supply/battery/temp"
wait_status '"state": "bypass_retry"'
grep -Fq '"bypass_result": "enable_failed"' "$STATUS"
grep -q '"applied_bypass": false' "$STATUS"
rmdir "$BYPASS_NODE"; printf '0\n' > "$BYPASS_NODE"
wait_status '"state": "temp_bypass"'
grep -Fq '"bypass_result": "enable_ok"' "$STATUS"
grep -q '"applied_bypass": true' "$STATUS"
[ "$(cat "$BYPASS_NODE")" = 1 ]
mv "$BYPASS_NODE" "$BYPASS_NODE.saved"; mkdir "$BYPASS_NODE"
printf '360\n' > "$RO_SYS/sys/class/power_supply/battery/temp"
wait_status '"reason": "bypass_disable_failed_retry"'
grep -Fq '"applied_bypass": true' "$STATUS"
rmdir "$BYPASS_NODE"; mv "$BYPASS_NODE.saved" "$BYPASS_NODE"
wait_status '"bypass_result": "disable_ok"'
grep -Fq '"applied_bypass": false' "$STATUS"
[ "$(cat "$BYPASS_NODE")" = 0 ]
echo "PASS: closed-loop checks including sensor failure, bypass write failure and recovery"
