"""Local archive, export and charging cadence. Never probe a real power source."""
from pathlib import Path
import fcntl
import json
import os
import subprocess
import sys
import tempfile
import time

daemon, writer = (str(Path(x).resolve()) for x in sys.argv[1:])
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    mod = root / 'mod'
    rt = mod / 'runtime'
    rt.mkdir(parents=True)
    archive = rt / 'samples'
    command = [daemon, '--moddir', mod, '--sysfs-root', root, '--export-history']
    def rows():
        data = subprocess.check_output(command)
        return subprocess.check_output(['zstd', '-dc'], input=data).decode().splitlines()

    subprocess.run([writer, rt], check=True)
    parts = sorted(archive.glob('*.csv.zst'))
    assert len(parts) >= 3 and (archive / 'current.csv').stat().st_size > 0
    original = rows()
    assert all(len(row.split(',')) == 22 for row in original)
    assert original[0].endswith(',external_hint,cpu_temp_c') and len(original) == 10001
    assert [int(row.split(',')[0]) for row in original[1:]] == list(range(1700000000, 1700010000))
    # Interrupted publication: both forms, or only a sealed plain segment.
    raw = parts[0].with_suffix('')
    raw.write_bytes(subprocess.check_output(['zstd', '-dc', parts[0]]))
    assert rows() == original
    parts[0].unlink()
    assert rows() == original
    data = parts[1].read_bytes()
    parts[1].write_bytes(data[:-1])
    assert subprocess.run(command, stdout=subprocess.DEVNULL).returncode != 0
    parts[1].write_bytes(data)
    print('PASS: 10000 ordered samples, Zstd rotation, unfinished tail, interrupted publication and damaged frame')

    (mod / 'config.conf').write_text('POLL_SEC=30\nDRY_RUN=1\n')
    for name, value in {'usb/online':1, 'wireless/online':0, 'battery/status':'Charging',
                        'battery/temp':420, 'battery/current_now':-2000000,
                        'battery/capacity':75, 'battery/voltage_now':4000000}.items():
        node = root / 'sys/class/power_supply' / name
        node.parent.mkdir(parents=True, exist_ok=True)
        node.write_text(str(value))
    thermal = root/'sys/class/thermal'
    def zone(index, kind, raw):
        path = thermal/f'thermal_zone{index}'
        path.mkdir(parents=True, exist_ok=True)
        (path/'type').write_text(kind+'\n')
        (path/'temp').write_text(str(raw)+'\n')
        return path

    big = zone(22, 'cpu-0-1-usr', 68300)
    little = zone(7, 'CPU_THERMAL', 42510)
    for i, name in enumerate(['gpu', 'cpu-skin', 'battery', 'soc', 'gpu-cpu', 'cpu-limit', 'tsens_tz_sensor0']):
        zone(i, name, 94000)
    for i, value in enumerate(['', 0, 620, 68, 130001, '58000x', '80000\x00', '9'*80, -10000]):
        zone(40+i, 'cpu0', value)
    proc = subprocess.Popen(command[:-1])
    stamps = []
    cpu_readings = []
    try:
        cache = rt / 'history.csv'
        deadline = time.monotonic()+9
        while len(stamps) < 5 and time.monotonic() < deadline:
            assert proc.poll() is None
            status = rt/'status.json'
            if cache.exists() and status.exists() and len(cache.read_text().splitlines()) >= len(stamps)+2:
                live = json.loads(status.read_text())
                if live['ts'] != int(cache.read_text().splitlines()[-1].split(',')[0]):
                    continue
                assert live['temp_c'] == 42 and not live['want_charge_stop']
                cpu_readings.append((live['cpu_temp_c'], live['cpu_zone'], live['cpu_zones_valid']))
                stamps.append(time.monotonic())
                if len(stamps) == 1:
                    (big/'type').write_text('gpu\n')  # The index was recycled.
                if len(stamps) == 2:
                    (little/'temp').unlink()
                if len(stamps) == 3:
                    zone(7, 'CPU_THERMAL', 52600)
                if len(stamps) == 4:
                    zone(22, 'mtktscpu', 74000)
            time.sleep(.025)
        assert len(stamps) == 5 and 3.6 < stamps[-1]-stamps[0] < 6, stamps
    finally:
        proc.terminate()
        proc.wait(timeout=6)
    exported = rows()
    assert cpu_readings == [(68.3,22,2), (42.5,7,1), (None,None,0), (52.6,7,1), (74,22,2)], cpu_readings
    assert [r.split(',')[21] for r in exported[10001:10006]] == ['68.3','42.5','','52.6','74.0']
    assert all(row.rsplit(',',1)[0].endswith(',,,off,,,,') for row in exported[10001:])
    assert json.loads(status.read_text())['cpu_temp_c'] is None
    assert (big/'temp').read_text() == '74000\n' and (little/'temp').read_text() == '52600\n'
    print('PASS: CPU maximum, unrelated zones, invalid units, missing values, recycled IDs and recovery')
    assert exported[:10001] == original and exported[10001:] == cache.read_text().splitlines()[1:]
    print('PASS: legacy POLL_SEC=30, five mock connected samples in %.2fs, preserved archive' % (stamps[-1]-stamps[0]))

    def history(query, fail=False):
        result = subprocess.run(command[:-1] + ['--history', query], capture_output=True)
        assert (result.returncode != 0) == fail, (query, result.stderr)
        return result.stdout

    summary = history('list:0').decode().splitlines()
    assert len(summary) == 3 and summary[0].endswith(',2')
    index = archive/'.sessions-v1'
    saved = index.read_bytes()
    stamp = index.stat().st_ino
    assert history('list:0').decode().splitlines() == summary and index.stat().st_ino == stamp
    index.write_bytes(saved[:-1] + bytes([saved[-1]^1]))
    assert history('list:0').decode().splitlines() == summary and index.read_bytes() == saved
    parts[1].write_bytes(data[:-1] + bytes([data[-1]^1]))
    history('list:0', True)
    parts[1].write_bytes(data)
    assert history('list:0').decode().splitlines() == summary
    print('PASS: latest page checkpoint reused, corrupt index rebuilt, same-size archive damage detected')
    key = summary[-1].split(',')[0]
    assert summary[-1].endswith(',0,75,75,42.0,8000,10000')
    assert history(f'rows:{key}:9744:256').decode().splitlines() == [line.rstrip(',') for line in original[-256:]]
    history(f'rows:{key}:0:257', True)
    history(f'rows:{key}:9999:2', True)
    zipped = history(f'export:{key}:0:10000')
    assert subprocess.check_output(['zstd','-dc'], input=zipped).decode().splitlines() == original
    print('PASS: session across raw and Zstd segments, page limits, single-session export, no cross-session reads')

    guard = rt/'switch-stop.guard'
    guard.write_text('keep')
    fd = os.open(archive, os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_SH)
        history('clear-confirmed', True)
        assert rows() == exported
    finally:
        os.close(fd)
    history('clear', True)
    stale = archive/'.sessions-v1.123'
    stale.write_bytes(saved)
    history('clear-confirmed')
    assert not stale.exists()
    assert not index.exists()
    assert not cache.exists() and guard.read_text() == 'keep' and history('list:0') == b'0,0\n'
    print('PASS: clear requires confirmation, respects active readers and preserves recovery records')

    def point(ts, src='wired', mw='1000', soc=40):
        return f'{ts},39.0,41,43,500,500,{soc},thermal,{src},{mw},4000,hold,0,observe\n'
    tail = archive/'current.csv'
    tail.write_text(point(100)+point(101,mw='')+point(102,mw='-500',soc=41)+point(103,'none')+
                    point(104)+point(105,'wireless')+point(105,'wireless')+point(103,'wireless')+
                    ''.join(point(300+i*91) for i in range(40)))
    newest = history('list:0').decode().splitlines()
    older = history('list:14').decode().splitlines()
    assert len(newest) == 31 and len(older) == 15 and newest[0].endswith(',44')
    assert older[-1].endswith(',100,102,0,40,41,39.0,250,3')
    assert older[-3].endswith(',105,105,1,40,40,39.0,1000,2')
    assert len({line.split(',')[0] for line in newest[1:]+older[1:]}) == 44
    print('PASS: paged sessions, source switches, unplug, backwards clock, long gaps, signed average excluding missing power')

    # Rotate the live file twice. Reuse the first checkpoint, including the
    # open session, then compare against an uncached scan of both pages.
    tail.rename(archive/'0000000001.csv')
    assert history('list:0').decode().splitlines() == newest
    tail.write_text(point(3850) + point(4200))
    extended = history('list:0')
    tail.rename(archive/'0000000002.csv')
    assert history('list:0') == extended
    tail.write_text(point(4201))
    latest = history('list:0')
    assert latest.splitlines()[1].endswith(b',4200,4201,0,40,40,39.0,1000,2')
    assert history('list:14').splitlines()[1:] == [v.encode() for v in older[1:]]
    index.unlink()
    assert history('list:0') == latest
    print('PASS: incremental checkpoint across rotation, open sessions and older pages')

    history('clear-confirmed')
    def ready(ts):
        return point(ts).rstrip() + ',idle,idle,ready,500,0.1,0.2,0\n'
    # An RC.1 session may span an archived 14-column segment and an RC.2 tail.
    legacy = root/'rc1.csv'
    legacy.write_text(''.join(point(100+i) for i in range(61)))
    sealed = archive/'0000000001.csv.zst'
    compressed = subprocess.check_output(['zstd', '-c', legacy])
    sealed.write_bytes(compressed)
    tail.write_text(point(161) + ''.join(ready(162+i) for i in range(61)))
    assert history('list:0').splitlines()[1].endswith(b',100,222,0,40,40,39.0,1000,123')
    assert rows()[1:] == ([point(i).strip() + ','*8 for i in range(100,162)] +
                         [ready(i).strip()+',' for i in range(162,223)])
    assert history('profile').splitlines()[1:] == [b'wired,idle,38,61,1,1,500,500,500']
    assert sealed.read_bytes() == compressed
    print('PASS: RC.1 and RC.2 mixed session preserves every sample and excludes legacy rows from profile')
    history('clear-confirmed')
    tail.write_text(''.join(ready(100+i) for i in range(122)))
    assert history('profile').splitlines()[1] == b'wired,idle,38,122,2,2,500,500,500'
    old = rows()
    history('profile-reset-confirmed')
    assert len(history('profile').splitlines()) == 1 and rows() == old
    with tail.open('a') as out:
        out.write(''.join(ready(222+i) for i in range(30)))
    tail.rename(archive/'0000000001.csv')
    tail.write_text(''.join(ready(252+i) for i in range(31)))
    assert history('profile').splitlines()[1] == b'wired,idle,38,61,1,1,500,500,500'
    history('clear-confirmed')
    assert not (archive/'.learn-from').exists()
    print('PASS: 22-column history, advisory profile, reset without raw deletion across rotation')
