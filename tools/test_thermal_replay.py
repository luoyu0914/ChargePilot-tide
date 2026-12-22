"""Synthetic CSVs only. Optionally exercise the daemon export on a temporary archive."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

HEADER = ('ts,temp_c,pred_c,wall_c,current_ma,target_ma,soc,state,src,power_mw,voltage_mv,'
          'pred_signal,thermal_step_ma,control,screen,scene,shadow_state,shadow_ma,net_w,lead_c,external_hint\n')
replay = Path('build/thermal_replay')
daemon = None


def row(t, **values):
    template = f'{t},42.5,42.55,43.0,2500,2500,50,thermal,wired,10000,4000,hold,0,observe,idle,idle,ready,1800,0,0,0'
    fields = dict(zip(HEADER.strip().split(','), template.split(',')))
    fields.update(values)
    return ','.join(map(str, fields.values())) + '\n'


def compare(lines, *args):
    data = (HEADER + ''.join(lines)).encode()
    return json.loads(subprocess.check_output([replay, *args], input=data))


class TestReplay(unittest.TestCase):
    def test_paired_advice(self):
        rows = [row(t, temp_c=42.5 if t < 50 else 42.6,
                    shadow_state='warming' if t < 40 else 'ready') for t in range(80)]
        result = compare(rows)
        self.assertEqual((result['paired'], result['segments'], result['skipped']), (40, 1, 0))
        g, = result['groups']
        self.assertEqual((g['rc4_lower'], g['rc4_higher']), (30, 0))
        self.assertEqual(g['rc3']['tighter'], 0)
        self.assertEqual(g['rc4'], dict(tighter=30, mean_cut_ma=187.5, max_cut_ma=250,
                                        changes=1, external_hint=0))
        self.assertEqual(result, compare(r.replace(',1800,', ',1100,') for r in rows))

    def test_rc5_noisy_approach_and_surge(self):
        data = compare(row(t, temp_c=f'{(423 + (t>20) + t%3 - 1)/10:.1f}',
                           current_ma=3500, target_ma=3500) for t in range(60))
        g, = data['groups']
        self.assertEqual((g['paired'], g['rc5_lower'], g['rc5_higher']), (20, 20, 0))
        self.assertEqual((g['rc4']['max_cut_ma'], g['rc5']['max_cut_ma']), (0, 250))
        self.assertEqual((g['rc6_lower'], g['rc6_higher'], g['rc6']['max_cut_ma']), (20, 0, 500))
        data = compare(row(t, screen='interactive', scene='game', state='game_cap',
                           temp_c=(376+t//10)/10, wall_c=40, current_ma=2000, target_ma=2000)
                       for t in range(100))
        g, = data['groups']
        self.assertEqual((g['rc5_lower'], g['rc5']['changes'], g['rc5']['max_cut_ma']), (20, 2, 500))
        self.assertEqual(g['rc5'], g['rc6'])
        self.assertEqual((g['rc6_lower'], g['rc6_higher']), (0, 0))
        self.assertEqual(g['rc6'], g['rc7'])
        self.assertEqual((g['rc7_lower'], g['rc7_higher']), (0, 0))
        self.assertEqual(g['rc7'], g['rc8'])
        self.assertEqual((g['rc8_lower'], g['rc8_higher']), (0, 0))
        self.assertEqual(g['rc8'], g['rc9'])
        self.assertEqual((g['rc9_lower'], g['rc9_higher']), (0, 0))

    def test_rc7_quiet_reserve(self):
        data = compare(row(t, temp_c=42.4 if t < 50 else 42.5) for t in range(80))
        g, = data['groups']
        self.assertEqual((g['rc6']['max_cut_ma'], g['rc7']['max_cut_ma']), (0, 250))
        self.assertEqual((g['paired'], g['rc7_lower'], g['rc7_higher']), (40, 30, 0))

    def test_rc8_quiet_plateau(self):
        data = compare(row(t, temp_c=42.6) for t in range(320))
        g, = data['groups']
        self.assertEqual((g['rc7']['max_cut_ma'], g['rc8']['max_cut_ma']), (0, 100))
        self.assertEqual((g['paired'], g['rc8_lower'], g['rc8_higher']), (280, 20, 0))
        self.assertEqual(g['rc8']['changes'], 1)

    def test_rc9_heating_and_drift_reset(self):
        data = compare(row(t, temp_c=(387+min(t, 40)//5)/10, current_ma=8000, target_ma=8000)
                       for t in range(50))
        g, = data['groups']
        self.assertEqual((g['rc8']['max_cut_ma'], g['rc9']['max_cut_ma']), (0, 600))
        self.assertEqual((g['rc9_lower'], g['rc9_higher']), (10, 0))
        for skip in (0, 1):
            data = compare(row(t+skip*(t >= 80), temp_c=42.3 if t <= 150 else 42.4,
                               current_ma=2300, target_ma=2300) for t in range(170))
            g, = data['groups']
            self.assertEqual(data['segments'], 1+skip)
            self.assertEqual((g['rc9_lower'], g['rc9_higher']), (0 if skip else 10, 0))

    def test_clock_and_scene_breaks(self):
        for change in (dict(src='wireless'), dict(scene='game'), dict(wall_c='42.0'),
                       dict(control='active'), dict(screen='interactive', scene='screen')):
            lines = [row(t, **({} if t < 30 else change)) for t in range(60)]
            data = compare(lines)
            self.assertEqual((data['segments'], data['paired'], data['skipped']), (2, 0, 0))
        for jump in (-100, -1, 1):
            data = compare(row(200+t+(jump if t >= 30 else 0)) for t in range(60))
            self.assertEqual((data['segments'], data['paired']), (2, 0))
            self.assertIsNone(data['groups'][0]['rc4']['mean_cut_ma'])

    def test_game_handover_and_unknown_reset(self):
        lines = [row(t, state='game_cap' if t < 50 else 'thermal', scene='game', screen='interactive',
                     src='wireless', target_ma=1500 if t >= 50 else 2000) for t in range(60)]
        data = compare(lines)
        self.assertEqual((data['segments'], data['paired']), (1, 20))
        g, = data['groups']
        self.assertEqual((g['src'], g['scene'], g['rc4']['changes']), ('wireless', 'game', 1))
        data = compare(lines + [row(60, scene='game', screen='interactive', src='wireless',
                                     shadow_state='warming')])
        self.assertEqual((data['segments'], data['paired']), (2, 20))

    def test_exclusions(self):
        for value in (dict(control='pending'), dict(control='yielded'), dict(state='bypass_active'),
                      dict(state='manual_stop'), dict(state='hard_cutoff'), dict(state='game_cap'),
                      dict(screen='interactive'), dict(shadow_state='paused'), dict(shadow_state='off'),
                      dict(soc=100), dict(src='none'), dict(current_ma=0), dict(target_ma=999),
                      dict(temp_c=45), dict(scene='unknown')):
            lines = [row(t, **(value if t == 30 else {})) for t in range(61)]
            result = compare(lines)
            self.assertEqual((result['segments'], result['paired'], result['skipped']), (2, 0, 1), value)

    def test_bounded_input_and_privacy(self):
        bad = [row(0).split(',ready')[0] + '\n', row(0).strip() + ',\n', 'x'*600 + row(0),
               row(0).split(',idle')[0] + ','*7 + '\n', row(0, scene='private.app'), row(0, soc='5\x000')]
        for name in ('ts', 'temp_c', 'current_ma', 'wall_c', 'soc', 'target_ma'):
            bad.extend(row(0, **{name: value}) for value in ('', 'inf', 'nan', '1.2e2', '-1', '9'*70, '42!'))
        data = compare(bad + [row(1700000000+t).replace('\n', '\r\n') for t in range(41)])
        self.assertEqual((data['skipped'], data['paired']), (len(bad), 1))
        self.assertNotIn('private.app', json.dumps(data))
        self.assertNotIn('1700000000', json.dumps(data))
        self.assertTrue(data['open_loop'])

    def test_floor_and_usage(self):
        low = [row(t, current_ma=500, target_ma=500) for t in range(50)]
        self.assertEqual(compare(low)['skipped'], 50)
        self.assertEqual(compare(low, '--floor-ma', '500')['paired'], 10)
        for args in ([], ['--floor-ma', '200'], ['--floor-ma', '5001'], ['private.app']):
            result = subprocess.run([replay, *args], input=b'private.app\n' if not args else HEADER.encode(),
                                    capture_output=True)
            self.assertEqual(result.returncode, 2)
            self.assertFalse(result.stdout)
            self.assertNotIn(b'private.app', result.stderr)

    def test_export_archive_and_session(self):
        if daemon is None:
            self.skipTest('pass --daemon to check zstd exports')
        with tempfile.TemporaryDirectory() as tmp:
            mod = Path(tmp) / 'mod'
            mock = Path(tmp) / 'mock'
            mock.mkdir()
            archive = mod / 'runtime/samples'
            archive.mkdir(parents=True)
            cmd = [daemon, '--moddir', mod, '--sysfs-root', mock]
            lines = [row(1700000000+t, temp_c=42.5 if t < 50 else 42.6) for t in range(80)]
            chunk = ''.join(lines[:45]).encode()
            compressed = subprocess.check_output(['zstd', '-c', f'--stream-size={len(chunk)}'], input=chunk)
            (archive/'0000000001.csv.zst').write_bytes(compressed)
            # New rows may carry very different CPU temperatures at the same battery temperature.
            tail = ''.join(line.rstrip()+','+('118.0' if i%2 else '38.0')+'\n'
                           for i, line in enumerate(lines[45:]))
            (archive/'current.csv').write_text(tail)
            key = subprocess.check_output(cmd+['--history', 'list:0']).decode().splitlines()[1].split(',')[0]
            for args in (['--export-history'], ['--history', f'export:{key}:0:80']):
                zst = subprocess.check_output(cmd+args)
                csv = subprocess.check_output(['zstd', '-dc'], input=zst)
                self.assertEqual(csv.decode(), HEADER.rstrip()+',cpu_temp_c\n'+
                                 ''.join(line.rstrip()+',\n' for line in lines[:45])+tail)
                result = subprocess.check_output([replay], input=csv)
                self.assertEqual(json.loads(result), compare(lines))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--daemon', type=Path)
    parser.add_argument('--replay', type=Path, default=replay)
    args = parser.parse_args()
    replay, daemon = args.replay, args.daemon
    unittest.main(argv=[__file__])
