#!/system/bin/sh
# ChargePilot-tide Standalone Hardware Interface Probe (STRICTLY READ-ONLY)
# Inspects power_supply, Xiaomi MCA, IMiCharge HAL, and generic control nodes
# without writing to any /sys node or modifying system state.

SYSROOT="${CP_SYSFS_ROOT:-}"

read_val() {
  if [ -r "$1" ]; then
    head -n 1 "$1" 2>/dev/null | tr -d '\r\n'
  else
    printf '(unreadable)'
  fi
}

check_node() {
  label="$1"
  rel="$2"
  full="${SYSROOT}${rel}"
  if [ -e "$full" ]; then
    mode=$(ls -ld "$full" 2>/dev/null | awk '{print $1}')
    owner=$(ls -ld "$full" 2>/dev/null | awk '{print $3 ":" $4}')
    val=$(read_val "$full")
    # Check actual write mode bits (uid=0 makes [ -w ] true even on 0444 read-only sysfs)
    case "$mode" in
      *w*)
        if [ -w "$full" ]; then
          wflag="writable"
        else
          wflag="ro(non-root)"
        fi
        ;;
      *)
        wflag="ro"
        ;;
    esac
    printf "  [FOUND/%-12s] %-20s %s  (%s %s)  val=%s\n" "$wflag" "$label" "$rel" "$mode" "$owner" "$val"
  else
    printf "  [ABSENT]             %-20s %s\n" "$label" "$rel"
  fi
}

echo "=== ChargePilot-tide Read-Only Device Probe ==="
echo "timestamp: $(date '+%Y-%m-%d %H:%M:%S %z' 2>/dev/null || date)"
echo "uid: $(id -u 2>/dev/null || echo unknown)"
echo "device: $(getprop ro.product.device 2>/dev/null || echo unknown)"
echo "model: $(getprop ro.product.model 2>/dev/null || echo unknown)"
echo "android: $(getprop ro.build.version.release 2>/dev/null || echo unknown)"
echo "kernel: $(uname -r 2>/dev/null || echo unknown)"
[ -n "$SYSROOT" ] && echo "sysfs_root_override: $SYSROOT"

echo ""
echo "--- Power Supply Snapshot ---"
for ps in battery usb wireless main; do
  dir="${SYSROOT}/sys/class/power_supply/$ps"
  [ -d "$dir" ] || continue
  drv=""
  if [ -L "$dir/device/driver" ]; then
    drv=$(basename "$(readlink "$dir/device/driver" 2>/dev/null)" 2>/dev/null)
  fi
  echo "[$ps] driver=${drv:-unknown}"
  for attr in online status capacity temp voltage_now current_now real_type type constant_charge_current constant_charge_current_max charge_control_limit input_suspend charging_enabled; do
    if [ -e "$dir/$attr" ]; then
      printf "  %-28s = %s\n" "$attr" "$(read_val "$dir/$attr")"
    fi
  done
done

echo ""
echo "--- Xiaomi MCA / Smart Charge Candidates ---"
check_node "mca_wired_curr"     "/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr"
check_node "xm_wired_curr"      "/sys/class/xm_power/charger/charger_thermal/wired_chg_curr"
check_node "mca_wireless_curr"  "/sys/devices/platform/soc/soc:mca_charger_thermal/wireless_chg_curr"
check_node "xm_wireless_curr"   "/sys/class/xm_power/charger/charger_thermal/wireless_chg_curr"
check_node "mca_smart_bypass"   "/sys/devices/platform/soc/soc:smart_charge/smart_bypass"
check_node "mca_smart_ichg"     "/sys/devices/platform/soc/soc:smart_charge/smart_ichg"
check_node "mca_soc_limit"      "/sys/devices/platform/soc/soc:mca_soc_limit/soc_limit_enable"
check_node "mca_input_suspend"  "/sys/devices/platform/soc/soc:mca_charge_interface/input_suspend"

echo ""
echo "--- Generic power_supply Control Candidates ---"
check_node "psy_fcc"            "/sys/class/power_supply/battery/constant_charge_current"
check_node "psy_fcc_max"        "/sys/class/power_supply/battery/constant_charge_current_max"
check_node "main_fcc_max"       "/sys/class/power_supply/main/constant_charge_current_max"
check_node "psy_ctrl_limit"     "/sys/class/power_supply/battery/charge_control_limit"
check_node "wls_curr_max"       "/sys/class/power_supply/wireless/current_max"
check_node "psy_chg_enabled"    "/sys/class/power_supply/battery/charging_enabled"
check_node "psy_batt_chg_en"    "/sys/class/power_supply/battery/battery_charging_enabled"
check_node "psy_chg_disable"    "/sys/class/power_supply/battery/charge_disable"
check_node "psy_input_suspend"  "/sys/class/power_supply/battery/input_suspend"
check_node "usb_input_suspend"  "/sys/class/power_supply/usb/input_suspend"

echo ""
echo "--- Vendor Binder Service Check (Read-Only) ---"
if [ -z "$SYSROOT" ] && command -v service >/dev/null 2>&1; then
  mi_chk=$(service check vendor.xiaomi.hardware.micharge.IMiCharge/default 2>&1)
  echo "IMiCharge: $mi_chk"
else
  echo "IMiCharge: skipped (mock mode or service command unavailable)"
fi

echo ""
echo "=== Probe Complete (Read-Only: 0 nodes modified) ==="
