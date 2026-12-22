SKIPMOUNT=true
PROPFILE=false
POSTFSDATA=false
LATESTARTSERVICE=true

# WIRED_PILOT_BEGIN
if grep -q '^wiredPilot=1$' "$MODPATH/module.prop"; then
  [ "$(id -u)" = 0 ] || abort "! Wired pilot requires root"
  ui_print "- Wired pilot: opt in under Diagnostics for persistent adaptive control"
fi

# WIRED_PILOT_END
OLD_MOD="/data/adb/modules/charge_pilot"

VERSION=$(sed -n 's/^version=//p' "$MODPATH/module.prop")
AUTHOR=$(sed -n 's/^author=//p' "$MODPATH/module.prop")
ui_print "- Installing ChargePilot-tide $VERSION (by $AUTHOR)"

# Preserve existing user configuration across upgrades
mkdir -p "$MODPATH/runtime" || abort "! Cannot create ChargePilot-tide runtime directory"
for REL in config.conf games.list app-rules.conf runtime/cloud-apps.tsv; do
  if [ -f "$OLD_MOD/$REL" ]; then
    ui_print "- Preserving $REL"
    cp -f "$OLD_MOD/$REL" "$MODPATH/$REL" || abort "! Failed to preserve $REL"
  fi
done
# Keep the private archive, never copy PID files or control records.
if [ -d "$OLD_MOD/runtime/samples" ]; then
  mkdir -p "$MODPATH/runtime/samples" || abort "! Cannot preserve samples"
  for SAMPLE in "$OLD_MOD/runtime/samples/"*.csv "$OLD_MOD/runtime/samples/"*.csv.zst "$OLD_MOD/runtime/samples/.learn-from"; do
    [ -f "$SAMPLE" ] || continue
    cp -f "$SAMPLE" "$MODPATH/runtime/samples/" || abort "! Failed to preserve samples"
  done
elif [ -s "$OLD_MOD/runtime/history.csv" ]; then
  mkdir -p "$MODPATH/runtime/samples" || abort "! Cannot migrate history"
  sed '1d;s/$/,,,,,,,,,,,/' "$OLD_MOD/runtime/history.csv" > "$MODPATH/runtime/samples/current.csv" || abort "! Cannot migrate history"
fi
# Only pre-marker installations inherit the old games.list pseudo behavior.
if [ ! -f "$OLD_MOD/module.prop" ] || [ -f "$OLD_MOD/runtime/fresh-app-defaults" ]; then
  : > "$MODPATH/runtime/fresh-app-defaults" || abort "! Cannot preserve app defaults"
fi
set_perm_recursive "$MODPATH" 0 0 0755 0644
if [ -d "$MODPATH/runtime/samples" ]; then
  set_perm_recursive "$MODPATH/runtime/samples" 0 0 0700 0600
fi
# Android ART may reject dynamically loaded code that is writable.
set_perm "$MODPATH/bin/app-labels.jar" 0 0 0444
set_perm "$MODPATH/bin/charged" 0 0 0755
set_perm "$MODPATH/bin/app-sync-parser" 0 0 0755
set_perm "$MODPATH/app-sync.sh" 0 0 0755
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755
set_perm "$MODPATH/action.sh" 0 0 0755

DEV=$(getprop ro.product.device 2>/dev/null)
if [ "$DEV" = OP5D06L1 ] && [ "$(getprop ro.product.model)" = PJX110 ]; then
  ui_print "- PJX110: monitor by default. Enable OEM policies once in Overview after connecting a cable. Recheck after upgrades."
elif [ -n "$DEV" ] && [ -f "$MODPATH/profiles/${DEV}.conf" ]; then
  ui_print "- Found ${DEV}.conf; model and interfaces will be checked at runtime"
else
  ui_print "- No exact profile for '${DEV:-unknown}'; auto-probe alone is read-only; check Diagnostics"
fi
ui_print "- Open KernelSU / APatch WebUI to configure ChargePilot-tide"
