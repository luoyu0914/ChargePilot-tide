#!/bin/sh
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
d=$(mktemp -d "${TMPDIR:-/tmp}/tide-sample.XXXXXX")
trap 'rm -rf "$d"' EXIT
ps=$d/sys/class/power_supply
mkdir -p "$ps/battery" "$ps/usb" "$ps/wireless" "$ps/bms" "$ps/vendor-private"
printf '%s\n' -3450000 > "$ps/battery/current_now"
printf '1\n' > "$ps/usb/online"
printf '0\n' > "$ps/wireless/online"
printf '1\n' > "$ps/battery/mmi_charging_enable"
printf '3\n' > "$ps/battery/charge_control_limit"
printf 'Not charging\n' > "$ps/battery/status"
printf 'never_collect\n' > "$ps/battery/serial_number"
printf 'never_collect\n' > "$ps/bms/temp"
printf '999999\n' > "$ps/vendor-private/current_now"
chmod 444 "$ps/battery/current_now"
CP_SYSFS_ROOT="$d" sh "$root/module/device-catalog.sh" sample > "$d/out"
grep -Fxq "$(printf 'battery/current_now\tro\t-3450000')" "$d/out"
grep -Fxq "$(printf 'battery/mmi_charging_enable\twbit\t1')" "$d/out"
grep -Fxq "$(printf 'battery/charge_control_limit\twbit\t3')" "$d/out"
grep -Fxq "$(printf 'battery/status\twbit\tNot charging')" "$d/out"
[ "$(tail -n 1 "$d/out")" = '.' ]
if grep -E 'never_collect|serial|vendor-private|999999' "$d/out"; then exit 1; fi
[ "$(cat "$ps/battery/charge_control_limit")" = 3 ]
[ "$(cat "$ps/battery/mmi_charging_enable")" = 1 ]
echo 'PASS: bounded power-supply readings, mode bits, private attributes excluded'

# All paths are simulated. A matching name never grants control permissions.
mkdir -p "$d/sys/devices/platform/soc/soc:smart_charge" "$d/sys/class/oplus_chg/battery" "$d/sys/class/hw_power/charger/charge_data"
printf '1\n' > "$d/sys/devices/platform/soc/soc:smart_charge/smart_bypass"
printf '1\n' > "$d/sys/class/oplus_chg/battery/mmi_charging_enable"
printf '0\n' > "$ps/battery/direct_charging_status"
printf '80\n' > "$ps/battery/batt_full_capacity"
printf '90\n' > "$ps/battery/charge_stop_level"
printf '1\n' > "$d/sys/class/hw_power/charger/charge_data/enable_charger"
vendor_case() {
  printf '%s\n' "$1" > "$d/mock_brand"
  CP_SYSFS_ROOT="$d" sh "$root/module/device-catalog.sh" sample > "$d/out"
  grep -q '^battery/current_now' "$d/out"
  [ "$(tail -n 1 "$d/out")" = '.' ]
  actual=$(grep -E '^(mca|xm|oplus|vivo|samsung|pixel|huawei)/' "$d/out" | cut -f1)
  [ "$actual" = "$2" ] || { echo "Unexpected $1 rows: $actual"; exit 1; }
}
vendor_case Redmi mca/smart_bypass
vendor_case OnePlus oplus/mmi_charging_enable
vendor_case iQOO vivo/direct_charging_status
vendor_case SAMSUNG samsung/batt_full_capacity
vendor_case Google pixel/charge_stop_level
vendor_case HONOR huawei/enable_charger
vendor_case Other ''
echo 'PASS: six independent vendor candidate sets and generic-only fallback'

chmod 644 "$ps/battery/current_now"
printf '%s\n' -2000000 > "$ps/battery/current_now"
chmod 444 "$ps/battery/current_now"
printf '500000\n' > "$ps/battery/input_current_limit"
printf '1200000\n' > "$ps/usb/current_now"
printf '500\n' > "$ps/wireless/current_max"
for name in Xiaomi POCO; do vendor_case "$name" mca/smart_bypass; done
for name in OPPO realme Oplus; do vendor_case "$name" oplus/mmi_charging_enable; done
vendor_case vivo vivo/direct_charging_status
vendor_case Huawei huawei/enable_charger
echo 'PASS: vendor aliases keep separate candidate sets in mixed mock trees'
for name in nubia REDMAGIC ZTE; do
  vendor_case "$name" ''
  grep -Fxq "$(printf 'battery/current_now\tro\t-2000000')" "$d/out"
  grep -Fxq "$(printf 'battery/input_current_limit\twbit\t500000')" "$d/out"
  grep -Fxq "$(printf 'usb/current_now\twbit\t1200000')" "$d/out"
  grep -Fxq "$(printf 'wireless/current_max\twbit\t500')" "$d/out"
  grep -Fxq "$(printf 'battery/charge_control_limit\twbit\t3')" "$d/out"
done
echo 'PASS: NX729J-like generic snapshots preserve distinct signed battery, input, cap and level values'

printf 'OnePlus\n' > "$d/mock_brand"
printf '3\n' > "$d/sys/class/oplus_chg/battery/cool_down"
printf '1234\n' > "$d/sys/class/oplus_chg/battery/serial_number"
CP_SYSFS_ROOT="$d" sh "$root/module/device-catalog.sh" oplus-extra > "$d/out"
grep -Fxq "$(printf 'battery/cool_down\twbit\t3')" "$d/out"
[ "$(wc -l < "$d/out")" -eq 2 ]
CP_SYSFS_ROOT="$d" sh "$root/module/device-catalog.sh" sample > "$d/out"
if grep -E 'cool_down|serial_number' "$d/out"; then exit 1; fi
echo 'PASS: PJX local extra readings are separate from uploadable samples'

mca=$d/sys/devices/platform/soc/soc:mca_charger_thermal
mkdir -p "$mca"
printf 'OS4.0.100.1.XHPCNXM\n' > "$d/mock_firmware"
printf '0\n' > "$mca/wired_chg_curr"
printf '500000\n' > "$mca/wireless_chg_curr"
CP_SYSFS_ROOT="$d" sh "$root/module/device-catalog.sh" warsaw-check > "$d/out"
[ "$(paste -sd, "$d/out")" = 'OS4.0.100.1.XHPCNXM,1,0,0,500000,1,0,.' ]
printf 'invalid\n' > "$ps/usb/online"
rm "$mca/wired_chg_curr"
CP_SYSFS_ROOT="$d" sh "$root/module/device-catalog.sh" warsaw-check > "$d/out"
[ "$(paste -sd, "$d/out")" = 'OS4.0.100.1.XHPCNXM,?,0,?,500000,?,0,.' ]
CP_SYSFS_ROOT="$d" sh "$root/module/device-catalog.sh" sample > "$d/out"
if grep -q XHPCNXM "$d/out"; then exit 1; fi
printf 'OS4.0 private\n' > "$d/mock_firmware"
if CP_SYSFS_ROOT="$d" sh "$root/module/device-catalog.sh" warsaw-check; then exit 1; fi
echo 'PASS: warsaw local firmware and MCA readings never enter public samples'
