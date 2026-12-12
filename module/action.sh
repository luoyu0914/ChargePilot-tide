#!/system/bin/sh
MODDIR=${0%/*}
STATUS="$MODDIR/runtime/status.json"

echo "=== ChargePilot-tide Status ==="
if [ -f "$STATUS" ]; then
  cat "$STATUS"
else
  echo "status.json not found; daemon may still be initializing."
fi
