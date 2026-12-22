"""Exercise real daemon paths against isolated, synthetic MCA files only."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

MCA = '/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr'
XM = '/sys/class/xm_power/charger/charger_thermal/wired_chg_curr'


def check(device, model, paths, baseline, override=False):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        status = root / 'runtime/status.json'

        def put(name, value):
            node = root / name.lstrip('/')
            node.parent.mkdir(parents=True, exist_ok=True)
            node.write_text(f'{value}\n')
            return node

        def expect(predicate):
            end = time.monotonic() + 9
            row = {}
            while time.monotonic() < end:
                assert proc.poll() is None
                if status.exists():
                    row = json.loads(status.read_text())
                    if predicate(row):
                        return row
                time.sleep(.1)
            raise AssertionError((device, row.get('hal'), row.get('reason')))

        cfg = 'DRY_RUN=0\nPOLL_SEC=1\nMAX_MA_WIRED=3000\nCHARGE_MODE=thermal'
        if override:
            cfg += f'\nHAL_OVERRIDE_ENABLE=1\nHAL_WIRED_UNIT=uA\nHAL_WIRED_NODE={paths[0]}'
        put('config.conf', cfg)
        put('mock_screen', 'idle')
        put('mock_fg_pkg', '')
        put('proc/sys/kernel/random/boot_id', '00000000-0000-0000-0000-000000000001')
        psy = 'sys/class/power_supply/'
        for name, val in [('usb/online', 1), ('wireless/online', 0), ('battery/status', 'Charging'),
                          ('battery/temp', 360), ('battery/capacity', 35), ('battery/voltage_now', 4100000),
                          ('battery/current_now', -1342000)]:
            put(psy + name, val)
        nodes = [put(path, baseline) for path in paths]
        proc = subprocess.Popen([sys.argv[1], '--moddir', tmp, '--sysfs-root', tmp],
                                env=dict(os.environ, CP_DEVICE_NAME=device, CP_MODEL_NAME=model))
        try:
            if override:
                row = expect(lambda r: r['limit_check'] == 'match')
                assert row['hal']['mca_check'] == 'none' and int(nodes[0].read_text()) == 3000000
            else:
                def diagnostic(state):
                    row = expect(lambda r: r['hal']['mca_check'] == state)
                    assert row['effective_dry_run'] and row['unverified_device']
                    assert not row.get('tide_pilot_ready') and not row.get('tide_pilot_authorized')
                    assert int(nodes[0].read_text()) == baseline
                diagnostic('consistent')
                if len(nodes) == 2:
                    put(XM, 4500000)
                    diagnostic('conflict')
                    put(XM, '6576000bad')
                    diagnostic('invalid')
                    put(XM, baseline)
                    put(psy + 'wireless/online', 1)
                    diagnostic('source')
                    put(psy + 'wireless/online', 0)
                    put(psy + 'usb/online', 0)
                    diagnostic('source')
                    put(psy + 'usb/online', 1)
                    diagnostic('sampling')
                    diagnostic('consistent')
                    baseline = 0
                    for path in paths:
                        put(path, baseline)
                    diagnostic('range')
        finally:
            proc.terminate()
            proc.wait(timeout=6)
        assert all(int(node.read_text()) == baseline for node in nodes)
        print('PASS:', device, 'explicit mock reduction and exit restore' if override else 'observation only')


check('myron', '25102RKBEC', [MCA, XM], 6576000)
check('popsicle', '2509FPN0BC', [XM], 22000000)
check('pandora', '25098PN5AC', [MCA], 4500000)
check('myron', '25102RKBEC', [MCA], 6576000, override=True)
