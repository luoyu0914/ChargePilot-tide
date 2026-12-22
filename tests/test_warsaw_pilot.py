"""Run only against temporary files. Pass a CP_WIRED_PILOT daemon."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


def put(name, value):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix('.new')
    tmp.write_text(str(value) + '\n')
    tmp.replace(path)


def wait(test, seconds=6):
    end = time.monotonic() + seconds
    row = {}
    while time.monotonic() < end:
        assert proc.poll() is None
        if status.exists():
            row = json.loads(status.read_text())
            if test(row):
                return row
        time.sleep(.05)
    raise AssertionError({k: row.get(k) for k in ('state','target_ma','tide_phase','tide_pilot_authorized','limit_check','reason')})


def request(text):
    put('runtime/tide.request', text)
    return wait(lambda r: not (root/'runtime/tide.request').exists() and r['ts'] > before)


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    status = root/'runtime/status.json'
    (root/'profiles').mkdir()
    shutil.copy('module/profiles/warsaw.conf', root/'profiles')
    put('mock_screen', 'idle')
    put('mock_fg_pkg', '')
    put('proc/sys/kernel/random/boot_id', '00000000-0000-0000-0000-000000000001')
    put('config.conf', 'DRY_RUN=0\nPOLL_SEC=1\nMAX_MA_WIRED=12000\nCHARGE_MODE=thermal')
    psy = 'sys/class/power_supply/'
    for key, value in [('usb/online', 1), ('wireless/online', 0), ('battery/status', 'Charging'),
                       ('battery/temp', 360), ('battery/capacity', 35), ('battery/voltage_now', 4100000),
                       ('battery/current_now', -4000000)]:
        put(psy + key, value)
    for device, scale in [('warsaw',1000), ('generic',1)]:
        node = root/'sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr'
        if device == 'generic':
            node = root/psy/'battery/constant_charge_current'
            put(psy+'battery/current_now',4000000)
            put('config.conf','DRY_RUN=0\nHAL_OVERRIDE_ENABLE=1\nHAL_WIRED_UNIT=mA\n'
                'HAL_WIRED_NODE=/sys/class/power_supply/battery/constant_charge_current')
        put(node, 15600*scale)
        status.unlink(missing_ok=True)
        proc = subprocess.Popen([sys.argv[1],'--moddir',root,'--sysfs-root',root],
            env=dict(os.environ, CP_DEVICE_NAME=device, CP_MODEL_NAME='M332BF' if device=='warsaw' else 'other'))
        try:
            first = wait(lambda r:r['limit_check']=='match')
            assert int(node.read_text()) == 12000*scale
            if '--check-release' in sys.argv:
                assert 'tide_pilot_authorized' not in first
                continue
            assert first['tide_pilot_authorized'] == 0
            before = first['ts']
            assert not request(f'reduce {proc.pid} {before}')['tide_pilot_authorized']
            for pid, age, qi in [(1,0,0),(proc.pid,20,0),(proc.pid,0,1)]:
                put(psy+'wireless/online',qi)
                before = json.loads(status.read_text())['ts']
                assert request(f'adaptive-v1 {pid} {before-age}')['tide_pilot_authorized'] == 0
                assert int(node.read_text()) == 12000*scale
            put(psy+'wireless/online','invalid')
            before = json.loads(status.read_text())['ts']
            assert not request(f'adaptive-v1 {proc.pid} {before}')['tide_pilot_ready']
            put(psy+'wireless/online',0)
            if device == 'generic':
                (root/psy/'wireless/online').unlink()
                (root/psy/'wireless').rmdir()
            wait(lambda r:r['tide_pilot_ready'])
            for seq in range(3):
                before = json.loads(status.read_text())['ts']
                row = request(f'adaptive-v1 {proc.pid} {before}')
                assert row['tide_phase']=='pilot' and row['limit_check']=='match', row.get('reason')
                cap = row['tide_cap_ma']
                assert 1000 <= cap <= 12000 and int(node.read_text()) == cap*scale
                if seq == 0:
                    put(psy+'battery/temp','invalid')
                    wait(lambda r:not r['sample_valid'])
                    assert int(node.read_text()) == cap*scale
                    put(psy+'battery/temp',360)
                    wait(lambda r:r['tide_phase']=='pilot')
                    assert int(node.read_text()) <= cap*scale
                    proc.terminate()
                    proc.wait(timeout=6)
                    status.unlink(missing_ok=True)
                    proc = subprocess.Popen(proc.args, env=dict(os.environ, CP_DEVICE_NAME=device,
                        CP_MODEL_NAME='M332BF' if device=='warsaw' else 'other'))
                    resumed = wait(lambda r:r['tide_phase']=='pilot')
                    assert resumed['tide_pilot_authorized'] and resumed['tide_cap_ma'] > 3000
                    before = resumed['ts']
                    assert not request('stop')['tide_pilot_authorized']
                    assert not (root/'runtime/tide.adaptive').exists()
                    assert int(node.read_text()) == 12000*scale
                elif seq == 1:
                    put(psy+'wireless/online',1)
                    wait(lambda r:r['tide_pilot_authorized'] and not r['tide_pilot_ready'] and r['tide_phase']!='pilot')
                    put(psy+'wireless/online',0)
                    wait(lambda r:r['tide_pilot_ready'])
                else:
                    node.write_text(str(700*scale))
                    wait(lambda r:r['tide_phase']=='yielded')
                    assert int(node.read_text()) == 700*scale
        finally:
            proc.terminate()
            proc.wait(timeout=6)
    if '--check-release' in sys.argv:
        print('PASS: packaged daemon refuses pilot under simulated roots')
        sys.exit(0)
    assert int(node.read_text()) == 700*scale
    print('PASS: profile uA and generic mA, PID, freshness, dual supply, real HAL reduction on mock files, gap, exit and external takeover')
