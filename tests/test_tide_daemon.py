"""Synthetic regular files only. The fixture binary is never packaged."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

fixture, normal = sys.argv[1:]
config = ('DRY_RUN=0\nTHERMAL_SHADOW=1\nHAL_OVERRIDE_ENABLE=1\nHAL_WIRED_NODE=/w\n'
          'HAL_WIRED_UNIT=uA\nHAL_WIRELESS_NODE=/q\nHAL_WIRELESS_UNIT=mA\n')
env = dict(os.environ, CP_DEVICE_NAME='synthetic', CP_MODEL_NAME='mock', CP_FIXTURE_FIRMWARE='fixture-1', CP_MOCK_SCREEN='idle')


def put(name, value):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + '.new')
    tmp.write_text(str(value))
    tmp.replace(path)


def wait_for(phase, timeout=6, check=lambda s: True):
    end = time.monotonic() + timeout
    row = {}
    while time.monotonic() < end:
        assert proc.poll() is None, proc.returncode
        if status.exists():
            row = json.loads(status.read_text())
            if row['tide_phase'] == phase and check(row):
                return row
        time.sleep(.06)
    raise AssertionError((phase, {k: row.get(k) for k in ('state', 'target_ma', 'tide_phase', 'tide_cap_ma', 'limit_result', 'reason')}))


def launch(binary):
    status.unlink(missing_ok=True)
    return subprocess.Popen([binary, '--moddir', root, '--sysfs-root', root], env=env)


def stop():
    proc.terminate()
    assert proc.wait(timeout=6) == 0
    assert json.loads(status.read_text())['tide_phase'] == 'stopped'


assert subprocess.run([fixture], timeout=3).returncode == 2
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    status = root / 'runtime/status.json'
    put('config.conf', config)
    put('proc/sys/kernel/random/boot_id', '00000000-0000-0000-0000-000000000001')
    put('mock_screen', 'idle')
    put('mock_fg_pkg', '')
    put('w', 12500000)
    put('q', 5500)
    psy = 'sys/class/power_supply/'
    for key, value in [('usb/online', 1), ('wireless/online', 0), ('battery/status', 'Charging'),
                       ('battery/temp', 390), ('battery/capacity', 35), ('battery/voltage_now', 4100000),
                       ('battery/current_now', -4000000)]:
        put(psy + key, value)
    wired = root / 'w'
    proc = launch(normal)
    try:
        first = wait_for('warming')
        assert first['tide_cap_ma'] == 0 and first['target_ma'] == 12000
    finally:
        stop()
    assert int(wired.read_text()) == 12500000
    print('PASS: normal daemon stays advisory on identical inputs', flush=True)
    env['CP_FIXTURE_FIRMWARE'] = 'fixture-2'
    proc = launch(fixture)
    try:
        assert wait_for('locked')['tide_cap_ma'] == 0
        assert int(wired.read_text()) == 12500000
    finally:
        stop()
    env['CP_FIXTURE_FIRMWARE'] = 'fixture-1'
    put(psy + 'wireless/online', 1)
    proc = launch(fixture)
    try:
        assert wait_for('locked')['limit_command'] == 'none'
        assert int(wired.read_text()) == 12500000 and int((root/'q').read_text()) == 5500
        put(psy + 'wireless/online', 0)
        first = wait_for('control')
        cap = first['tide_cap_ma']
        assert 1000 < cap < 12000 and cap == first['target_ma'] == int(wired.read_text())//1000
        put(psy + 'usb/online', 'unavailable')
        unknown = wait_for('locked')
        assert unknown['limit_check'] == 'none' and unknown['limit_command'] == 'none'
        assert int(wired.read_text()) == cap*1000
        put(psy + 'usb/online', 1)
        put(psy + 'battery/current_now', 'unavailable')
        assert wait_for('gap')['sample_valid']
        put(psy + 'battery/temp', 'unavailable')
        hold = wait_for('gap', check=lambda s: not s['sample_valid'])
        assert not hold['sample_valid'] and hold['tide_cap_ma'] <= cap
        wait_for('gap', 14, lambda s: s['tide_cap_ma'] == 1000)
        assert int(wired.read_text()) == 1000000
        put(psy + 'battery/current_now', -4000000)
        put(psy + 'battery/temp', 390)
        assert wait_for('rebuild')['tide_cap_ma'] == 1000
        proc.kill()
        proc.wait(timeout=5)
        env.pop('CP_FIXTURE_FIRMWARE')
        assert launch(fixture).wait(timeout=5) == 2
        assert int(wired.read_text()) == 1000000
        env['CP_FIXTURE_FIRMWARE'] = 'fixture-1'
        saved = root / 'original'
        wired.rename(saved)
        put('w', 1000000)
        assert launch(fixture).wait(timeout=5) == 2
        assert int(wired.read_text()) == int(saved.read_text()) == 1000000
        saved.replace(wired)
        print('PASS: wrong or missing firmware, dual supply and same-value replacement rejected', flush=True)
        proc = launch(fixture)
        assert wait_for('control')['tide_cap_ma'] == 1000
        put('config.conf', config + 'PRED_HORIZON_S=75\n')
        assert wait_for('control', check=lambda s: s['pred_horizon_s'] == 75)['tide_cap_ma'] == 1000
        put(psy + 'battery/status', 'Discharging')
        put(psy + 'usb/online', 0)
        wait_for('idle')
        assert int(wired.read_text()) == 12500000
        put(psy + 'usb/online', 1)
        put(psy + 'battery/status', 'Charging')
        assert wait_for('control', timeout=21)['tide_cap_ma'] == cap
    finally:
        stop()
    assert int(wired.read_text()) == 12500000
    print('PASS: bounded cold start, missing sensor, floor, recovery, hot reload and exit', flush=True)
    put('w', 800000)
    proc = launch(fixture)
    try:
        assert wait_for('locked')['tide_cap_ma'] == 0
        assert int(wired.read_text()) == 800000
    finally:
        stop()
    put(psy + 'wireless/online', 1)
    put(psy + 'usb/online', 0)
    put(psy + 'battery/temp', 410)
    proc = launch(fixture)
    try:
        row = wait_for('control')
        assert 1000 <= row['tide_cap_ma'] == int((root/'q').read_text()) < 5000
        (root/'q').write_text('700')
        assert wait_for('yielded')['tide_cap_ma'] == 0
    finally:
        stop()
    assert int((root/'q').read_text()) == 700
    print('PASS: lower OEM limit retained, wireless takeover never overwritten')
