#!/bin/sh
# Rebuild the checked-in dex-only jar, without Android framework stubs.
set -eu
here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
out="$here/../../module/bin/app-labels.jar"
tmp=$(mktemp -d "$here/.build.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/classes" "$tmp/dex"
javac --release 8 -Xlint:-options -encoding UTF-8 -g:none -d "$tmp/classes" "$here/AppLabels.java"
d8 --release --min-api 26 --output "$tmp/dex" "$tmp/classes"/*.class
python3 - "$tmp" <<'PY'
import pathlib, sys, zipfile
p = pathlib.Path(sys.argv[1]); dex = (p/'dex/classes.dex').read_bytes()
assert dex.startswith(b'dex\n') and not (p/'dex/classes2.dex').exists()
with zipfile.ZipFile(p/'app-labels.jar', 'w') as z:
    # Stored, epoch DOS timestamp: byte-reproducible with the same compiler versions.
    z.writestr(zipfile.ZipInfo('classes.dex'), dex)
PY
chmod 444 "$tmp/app-labels.jar"
mv -f "$tmp/app-labels.jar" "$out"
