"""Validate release identity and package an isolated module without test controls."""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


def channel(tag):
    match = re.fullmatch(r'v[0-9]+\.[0-9]+\.[0-9]+(?:-(beta|rc)\.[1-9][0-9]*)?', tag)
    if not match:
        raise ValueError(f'Unsupported release tag: {tag!r}')
    return match[1] or 'stable'


def validate(tag, root):
    kind = channel(tag)
    props = dict(line.split('=', 1) for line in (root / 'module.prop').read_text().splitlines() if '=' in line)
    if props['version'] != tag or not re.fullmatch('[1-9][0-9]*', props['versionCode']):
        raise ValueError('Version mismatch or invalid versionCode')
    feed = 'update.json' if kind == 'stable' else 'update-beta.json'
    if not props['updateJson'].endswith('/' + feed):
        raise ValueError('Wrong update channel')
    version = tag[1:]
    if f'const UI_VERSION = "{version}";' not in (root / 'webroot/app.js').read_text():
        raise ValueError('WebUI version mismatch')
    binary = (root / 'bin/charged').read_bytes()
    if 'wiredPilot' in props and props['wiredPilot'] != '1':
        raise ValueError('Invalid wiredPilot marker')
    pilot = props.get('wiredPilot') == '1'
    suffix = ' [wired-pilot]' if pilot else ''
    if f'ChargePilot-tide {version}{suffix}\0'.encode() not in binary:
        raise ValueError('Daemon version or build mismatch; rebuild from clean sources')
    if b'CP_FIXTURE_FIRMWARE' in binary or (pilot and kind != 'beta') or pilot != (b'tide.request' in binary):
        raise ValueError('Test daemon or invalid pilot channel')
    return pilot


def strip_pilot(path):
    lines = []
    skipping = False
    for line in path.read_text().splitlines(keepends=True):
        if 'WIRED_PILOT_BEGIN' in line and not skipping:
            skipping = True
        elif 'WIRED_PILOT_END' in line and skipping:
            skipping = False
        elif 'WIRED_PILOT_' in line:
            raise ValueError(f'Invalid pilot marker: {path}')
        elif not skipping:
            lines.append(line)
    result = ''.join(lines)
    if skipping or re.search(r'tide\.request|tide_pilot_|pilot-panel|wiredPilot|pilotCommand', result):
        raise ValueError(f'Unexpected pilot content: {path}')
    path.write_text(result)


def package(tag, output, extras):
    if output.suffix != '.zip':
        raise ValueError('Expected a .zip output path')
    root = Path('module')
    pilot = validate(tag, root)
    if extras and set(extras) != {'bin/libzstd.so.1', 'bin/ZSTD-LICENSE.txt'}:
        raise ValueError('Unsupported runtime extras')
    entries = ('META-INF module.prop customize.sh service.sh uninstall.sh action.sh config.conf '
               'games.list bin/charged bin/app-sync-parser bin/app-labels.jar app-catalog.sh '
               'device-catalog.sh app-sync.sh profiles webroot charge-control.sh').split()
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        stage = Path(tmp) / 'module'
        (stage / 'bin').mkdir(parents=True)
        for name in entries + extras:
            src = root / name
            if src.is_dir():
                shutil.copytree(src, stage / name, ignore=shutil.ignore_patterns('*.tmp', '*.DS_Store'))
            else:
                shutil.copyfile(src, stage / name)
        if not pilot:
            for name in ('customize.sh', 'webroot/app.js', 'webroot/index.html'):
                strip_pilot(stage / name)
        for name in ('bin/charged', 'bin/app-sync-parser', 'service.sh', 'uninstall.sh', 'action.sh',
                     'META-INF/com/google/android/update-binary'):
            (stage / name).chmod(0o755)
        archive = Path(tmp).resolve() / 'module.zip'
        subprocess.run(['zip', '-qr', archive, *entries, *extras], check=True, cwd=stage)
        archive.replace(output)


if __name__ == '__main__':
    tag = sys.argv[1]
    if len(sys.argv) == 2:
        print(channel(tag))
    else:
        package(tag, Path(sys.argv[2]), sys.argv[3:])
