#!/system/bin/sh
# Read-only bridge. No installer or daemon invokes this script.
set -eu
# Brand selects optional read-only observations, never write authority.
brand() {
  if [ -n "${CP_SYSFS_ROOT:-}" ]; then
    head -n 1 "$CP_SYSFS_ROOT/mock_brand" 2>/dev/null || :
  else
    getprop ro.product.brand 2>/dev/null || :
  fi
}
reading() {
  path=$2
  [ -f "$path" ] && [ ! -L "$path" ] || return 0
  bits=$(LC_ALL=C ls -ld "$path" 2>/dev/null | cut -c1-10)
  case "$bits" in *w*) mode=wbit;; -?????????) mode=ro;; *) mode=unknown;; esac
  value='?'
  if [ -r "$path" ]; then
    raw=''; { IFS= read -r raw < "$path" || :; } 2>/dev/null
    case "${1#*/}:$raw" in
      status:Charging|status:Discharging|status:Full|status:Unknown|'status:Not charging') value=$raw;;
      status:*|charge_behaviour:*) :;;
      *) digits=${raw#-}; case "$digits" in ''|*[!0-9]*) :;; *) [ "${#digits}" -gt 10 ] || value=$raw;; esac;;
    esac
  fi
  printf '%s\t%s\t%s\n' "$1" "$mode" "$value"
}
vendor_readings() {
  sys=${CP_SYSFS_ROOT:-}/sys
  case "$(brand | LC_ALL=C tr '[:upper:]' '[:lower:]')" in
    xiaomi|redmi|poco)
      reading mca/wired_chg_curr "$sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr"
      reading mca/wireless_chg_curr "$sys/devices/platform/soc/soc:mca_charger_thermal/wireless_chg_curr"
      reading mca/smart_bypass "$sys/devices/platform/soc/soc:smart_charge/smart_bypass"
      reading xm/wired_chg_curr "$sys/class/xm_power/charger/charger_thermal/wired_chg_curr"
      reading xm/wireless_chg_curr "$sys/class/xm_power/charger/charger_thermal/wireless_chg_curr" ;;
    oppo|oneplus|realme|oplus)
      reading oplus/mmi_charging_enable "$sys/class/oplus_chg/battery/mmi_charging_enable"
      reading oplus/fast_charge "$sys/class/oplus_chg/battery/fast_charge"
      reading oplus/usb_status "$sys/class/oplus_chg/usb/usb_status" ;;
    vivo|iqoo)
      reading vivo/direct_charging_enabled "$sys/class/power_supply/battery/direct_charging_enabled"
      reading vivo/direct_charging_status "$sys/class/power_supply/battery/direct_charging_status" ;;
    samsung)
      reading samsung/batt_slate_mode "$sys/class/power_supply/battery/batt_slate_mode"
      reading samsung/batt_full_capacity "$sys/class/power_supply/battery/batt_full_capacity"
      reading samsung/batt_current_ua_now "$sys/class/power_supply/battery/batt_current_ua_now" ;;
    google)
      reading pixel/charge_start_level "$sys/class/power_supply/battery/charge_start_level"
      reading pixel/charge_stop_level "$sys/class/power_supply/battery/charge_stop_level" ;;
    honor|huawei)
      reading huawei/enable_charger "$sys/class/hw_power/charger/charge_data/enable_charger"
      reading huawei/iin_thermal "$sys/class/hw_power/charger/charge_data/iin_thermal" ;;
  esac
}
case "${1:-}" in
  info)
    # Only public model properties. Do not dump getprop, build fingerprints or logs.
    for prop in ro.product.brand ro.board.platform ro.build.version.release; do
      value=$(getprop "$prop" 2>/dev/null || :)
      printf '%s\n' "$value"
    done
    # Omit build suffixes (may include private host/user information).
    uname -r | cut -d- -f1 | cut -c1-32
    printf '.\n' ;;
  sample)
    # One user-initiated snapshot. Fixed paths only; no identifiers, serials,
    # debugfs, active tests or writes. The fixture root is only used by tests.
    [ "$#" = 1 ] || exit 2
    base=${CP_SYSFS_ROOT:-}/sys/class/power_supply
    for supply in battery usb ac wireless main bms charger dc; do
      [ -d "$base/$supply" ] || continue
      for attr in online status temp voltage_now current_now input_current_limit current_max \
          constant_charge_current constant_charge_current_max charge_control_limit \
          charge_control_limit_max charging_enabled battery_charging_enabled charge_disable \
          mmi_charging_enable input_suspend charging_suspend charge_behaviour bypass_charging; do
        reading "$supply/$attr" "$base/$supply/$attr"
      done
    done
    vendor_readings
    printf '.\n' ;;
  warsaw-check)
    # Local export only. Never include these fields in the catalog sample.
    [ "$#" = 1 ] || exit 2
    sys=${CP_SYSFS_ROOT:-}/sys
    if [ -n "${CP_SYSFS_ROOT:-}" ]; then
      firmware=$(head -n 1 "$CP_SYSFS_ROOT/mock_firmware" 2>/dev/null || :)
    else
      [ "$(getprop ro.product.device)" = warsaw ] && [ "$(getprop ro.product.model)" = M332BF ] || exit 3
      firmware=$(getprop ro.build.version.incremental)
    fi
    case "$firmware" in OS[0-9]*.*) ;; *) exit 3;; esac
    case "$firmware" in *[!A-Z0-9.]* ) exit 3;; esac
    [ "${#firmware}" -le 64 ] || exit 3
    number() {
      value=''
      { IFS= read -r value < "$1" || :; } 2>/dev/null
      case "$value" in ''|*[!0-9]*) value='?';; esac
      [ "${#value}" -le 10 ] || value='?'
      printf '%s\n' "$value"
    }
    supply() {
      number "$sys/class/power_supply/usb/online"
      number "$sys/class/power_supply/wireless/online"
    }
    printf '%s\n' "$firmware"
    supply
    number "$sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr"
    number "$sys/devices/platform/soc/soc:mca_charger_thermal/wireless_chg_curr"
    supply
    printf '.\n' ;;
  oplus-extra)
    # Local diagnostic panel only; never part of an upload. No directory scans.
    [ "$#" = 1 ] || exit 2
    case "$(brand | LC_ALL=C tr '[:upper:]' '[:lower:]')" in oneplus) ;; *) exit 3;; esac
    root=${CP_SYSFS_ROOT:-}/sys/class/oplus_chg
    for key in battery/cool_down battery/charging_enable battery/battery_fcc \
        battery/battery_rm battery/charge_counter battery/fast_chg_type \
        usb/fast_chg_type usb/otg_online usb/usb_online usb/usb_temp \
        common/protocol_type common/adapter_power common/cool_down; do
      reading "$key" "$root/$key"
    done
    printf '.\n' ;;
  lookup)
    [ "$#" = 2 ] || exit 2
    case "$2" in ''|unknown|*[!a-zA-Z0-9_.-]*) exit 2;; esac
    [ "${#2}" -le 63 ] || exit 2
    # No user curlrc, redirects, proxy credentials or unverified TLS fallback.
    [ -x /system/bin/curl ] || exit 3
    /system/bin/curl -q --proto '=https' --noproxy '*' --connect-timeout 4 --max-time 8 \
      --max-filesize 32768 -fsS "https://tide.luoyi0914.cn/api/v1/devices?device=$2&limit=10" ;;
  *) exit 2 ;;
esac
