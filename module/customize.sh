SKIPMOUNT=true
PROPFILE=false
POSTFSDATA=false
LATESTARTSERVICE=true

OLD_MOD="/data/adb/modules/charge_pilot"

VERSION=$(sed -n 's/^version=//p' "$MODPATH/module.prop")
AUTHOR=$(sed -n 's/^author=//p' "$MODPATH/module.prop")
ui_print "- Installing ChargePilot-tide $VERSION (by $AUTHOR)"

# Preserve existing user configuration across upgrades
if [ -f "$OLD_MOD/config.conf" ]; then
  ui_print "- Preserving existing config.conf"
  cp -f "$OLD_MOD/config.conf" "$MODPATH/config.conf"
fi
if [ -f "$OLD_MOD/games.list" ]; then
  ui_print "- Preserving existing games.list"
  cp -f "$OLD_MOD/games.list" "$MODPATH/games.list"
fi

mkdir -p "$MODPATH/runtime" || abort "! Cannot create ChargePilot-tide runtime directory"
for REL in app-rules.conf runtime/cloud-apps.tsv; do
  if [ -f "$OLD_MOD/$REL" ]; then
    ui_print "- Preserving $REL"
    cp -f "$OLD_MOD/$REL" "$MODPATH/$REL" || abort "! Failed to preserve $REL"
  fi
done
# Only pre-marker installations inherit the old games.list pseudo behavior.
if [ ! -f "$OLD_MOD/module.prop" ] || [ -f "$OLD_MOD/runtime/fresh-app-defaults" ]; then
  : > "$MODPATH/runtime/fresh-app-defaults" || abort "! Cannot preserve app defaults"
fi
set_perm_recursive "$MODPATH" 0 0 0755 0644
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
