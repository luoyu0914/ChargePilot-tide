"""Crash and restart the host daemon against an inverted mock stop switch."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    mod = root / 'module'
    runtime = mod / 'runtime'
    runtime.mkdir(parents=True)
    boot = root / 'proc/sys/kernel/random/boot_id'
    boot.parent.mkdir(parents=True)
    original = '00000000-0000-0000-0000-0000000000ab'
    boot.write_text(original)
    ps = root / 'sys/class/power_supply'
    for name, value in {'usb/online': 1, 'wireless/online': 0, 'battery/temp': 350,
                        'battery/status': 'Charging', 'battery/voltage_now': 4000000,
                        'battery/current_now': 2000000, 'battery/capacity': 95,
                        'battery/charging_enabled': 1}.items():
        path = ps / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_text(str(value))
    node = ps / 'battery/charging_enabled'
    cfg = mod / 'config.conf'
    config = ('POLL_SEC=1\nSOC_LIMIT_ENABLE=1\nSOC_MAX=80\nSOC_PREFER_BYPASS=0\n'
              'HAL_OVERRIDE_ENABLE=1\nHAL_STOP_NODE=/sys/class/power_supply/battery/charging_enabled\n'
              'HAL_STOP_ON_VAL=0\nHAL_STOP_OFF_VAL=1\n')
    cfg.write_text(config + 'DRY_RUN=0\n')
    args = [sys.argv[1], '--moddir', str(mod), '--sysfs-root', str(root)]
    status = runtime / 'status.json'
    guard = runtime / 'switch-stop.guard'
    boot.unlink()
    proc = subprocess.Popen(args)
    try:
        for _ in range(100):
            if status.exists(): break
            assert proc.poll() is None
            time.sleep(.05)
        state = json.loads(status.read_text())
        assert state['effective_dry_run'] and state['boot_unavailable'] and not state['restore_pending']
        assert state['manual_charge_action'] == 'unavailable' and not guard.exists()
        assert node.read_text() == '1'
        boot.write_text(original)
        (runtime/'reprobe.trigger').touch()
        for _ in range(100):
            if json.loads(status.read_text())['applied_stop']: break
            time.sleep(.05)
        state = json.loads(status.read_text())
        assert state['applied_stop'] and not state['boot_unavailable'] and node.read_text() == '0'
    finally:
        proc.terminate()
        proc.wait(timeout=5)
    assert node.read_text() == '1' and not guard.exists()
    status.unlink()
    print('PASS: no boot identity forces observation; reprobe enables configured inverted stop after recovery')
    proc = subprocess.Popen(args)
    try:
        for _ in range(100):
            if status.exists() and json.loads(status.read_text())['applied_stop']:
                break
            assert proc.poll() is None
            time.sleep(.05)
        else:
            raise AssertionError('mock stop not applied')
    finally:
        proc.kill()
        proc.wait(timeout=5)
    assert node.read_text() == '0' and guard.is_file()
    saved = guard.read_bytes()
    cfg.write_text(config + 'DRY_RUN=1\n')

    def check(blocked=True):
        before = node.stat().st_mtime_ns
        subprocess.run(args + ['--once'], check=True, timeout=8)
        report = json.loads(status.read_text())
        assert report['stop_unconfirmed'] == blocked and report['effective_dry_run']
        assert guard.exists() == blocked and node.stat().st_mtime_ns == before

    boot.unlink()
    check()
    boot.write_text('-' * 36)
    check()
    boot.write_text(original.upper())
    check()
    node.write_text('1junk')
    check()
    node.write_text('1\n')
    guard.write_bytes(saved[:-1])
    check()
    guard.write_bytes(saved)
    guard.chmod(0o644)
    check()
    guard.chmod(0o600)
    print('PASS: invalid boot, malformed readback and damaged or public stop guards fail closed')

    # No PID files or live process in the uninstall fixture.
    scratch = root / 'uninstall'
    (scratch / 'runtime').mkdir(parents=True)
    script = scratch / 'uninstall.sh'
    shutil.copyfile(Path(__file__).resolve().parents[1] / 'module/uninstall.sh', script)
    copy = scratch / 'runtime' / guard.name
    copy.write_bytes(saved)
    result = subprocess.run(['sh', str(script)], capture_output=True, timeout=5)
    assert result.returncode == 1 and b'bypass unconfirmed' in result.stderr and copy.exists()
    check(False)
    print('PASS: uninstall preserves switch warning without telemetry; verified inverted off clears read-only')

    # The daemon remains alive. A system-side change must not trigger a reassertion.
    status.unlink()
    cfg.write_text(config + 'DRY_RUN=0\n')
    proc = subprocess.Popen(args)
    try:
        def wait_state(predicate):
            for _ in range(120):
                assert proc.poll() is None
                if status.exists():
                    state = json.loads(status.read_text())
                    if predicate(state): return state
                time.sleep(.05)
            raise AssertionError('mock stop transition timed out')

        first = wait_state(lambda s: s['applied_stop'])
        assert first['stop_result'] == 'enable_ok' and first['stop_check'] == 'match'
        node.write_text('1')
        stamp = node.stat().st_mtime_ns
        warning = wait_state(lambda s: s['stop_unconfirmed'])
        assert warning['effective_dry_run'] and warning['stop_check'] == 'unconfirmed'
        assert warning['manual_charge_action'] == 'unavailable' and guard.exists()
        # Remove the stop request explicitly; low SOC alone respects the 300 s hold.
        cfg.write_text(config.replace('SOC_LIMIT_ENABLE=1', 'SOC_LIMIT_ENABLE=0') + 'DRY_RUN=0\n')
        (runtime/'reprobe.trigger').touch()
        after = wait_state(lambda s: not s['stop_unconfirmed'] and not s['effective_dry_run'])
        assert not after['applied_stop'] and after['stop_check'] == 'none' and not guard.exists()
    finally:
        proc.terminate()
        proc.wait(timeout=5)
    assert node.read_text() == '1' and node.stat().st_mtime_ns == stamp
    print('PASS: live inverted stop drift pauses; matching off reprobe and exit do not rewrite')
