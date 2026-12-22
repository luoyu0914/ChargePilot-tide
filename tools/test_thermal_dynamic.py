"""Exercise the actual engine and advisory sampler on synthetic inputs only."""
import argparse
import csv
import io
from itertools import islice
import os
import subprocess
import sys
import unittest

import thermal_adaptive
import thermal_balance
import thermal_glide
import thermal_inertia
import thermal_margin
import thermal_qualify
import thermal_recovery
import thermal_return
import thermal_settle
import thermal_steps
from thermal_dynamic import CLOCKS, END, analyze, collect, write_summary

loop = 'build/thermal_dynamic'


class FocusedTests(unittest.TestCase):
    def paired(self, mode, keys, methods):
        args = ['--cases', *[','.join(key) for key in reversed(keys)]]
        grouped = subprocess.check_output([loop, mode, *args])
        solo = subprocess.check_output([loop, mode, '--solo', *args])
        self.assertEqual(grouped, solo)
        reader = csv.DictReader(io.StringIO(grouped.decode()))
        rows = list(reader)
        fields = reader.fieldnames[:5] + (['sensor'] if 'sensor' in reader.fieldnames else [])
        self.assertEqual([(tuple(row[k] for k in fields), row['method']) for row in rows],
                         [(key, m) for key in keys for m in methods])
        return rows

    def test_recovery_and_adaptive(self):
        rows = self.paired('--recovery', [('pulse', '110', '42', '48', 'failure')], thermal_recovery.METHODS)
        self.assertEqual([int(row['up_on_resume']) for row in rows], [3, 0, 0, 0, 0, 0])
        rows = self.paired('--adaptive', [('pulse', '85', '24', '12', 'stall')], thermal_adaptive.METHODS)
        self.assertEqual([int(row['timeout20']) for row in rows], [0, 0, 1])
        self.assertNotEqual(rows[1]['guarded_resumes'], rows[2]['guarded_resumes'])

    def test_policy_splits(self):
        for mode, key, methods, over in [
                ('--inertia', thermal_inertia.CASE, thermal_inertia.METHODS, [146.4, 0, 142.6, 0]),
                ('--steps', thermal_inertia.COUNTER, thermal_steps.METHODS, [1689.6, 2716.5, 921.2, 863.4, 863.4]),
                ('--balance', thermal_balance.CASE, thermal_balance.METHODS, [126.5, 126.5, 0, 126.5, 0])]:
            with self.subTest(mode=mode):
                rows = self.paired(mode, [key], methods)
                self.assertEqual([float(row['over_s']) for row in rows], over)

    def test_margin_counterexamples(self):
        keys = [('steady', '85', '24', '12', 'regular', 'normal'),
                ('stress', '110', '42', '48', 'mixed', 'normal'), *thermal_margin.CASES]
        rows = self.paired('--margin', keys, thermal_margin.METHODS)
        self.assertTrue(all(int(row['up_on_resume']) == 0 for row in rows))
        self.assertEqual([float(row['over_s']) for row in rows if row['clock'] in ('shift_stall', 'edge_fail')
                          and row['method'] in ('efficient', 'recheck')], [150.7, 0, 0, 72.2])

    def test_settle_pairs(self):
        old = set(thermal_margin.grid())
        fresh = set(thermal_settle.validation())
        self.assertEqual((len(fresh), len(old | fresh)), (256, 2608))
        self.assertFalse({k[1:4] for k in old} & {k[1:4] for k in fresh})
        wanted = {*thermal_settle.CASES, ('stress', '110', '42', '48', 'mixed', 'normal'),
                  thermal_margin.CASES[0], (*thermal_settle.FRESH[:4], 'late_stall', 'wander')}
        keys = [key for key in thermal_settle.grid() if key in wanted]
        self.assertEqual(len(keys), len(wanted))
        rows = self.paired('--settle', keys, thermal_settle.METHODS)
        out = io.StringIO()
        writer = csv.DictWriter(out, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
        lines = out.getvalue().splitlines()
        runs = thermal_settle.collect(lines, lambda: keys)
        steady = runs[thermal_settle.STEADY]
        self.assertEqual([steady[m]['edits'] for m in thermal_settle.TRACED], [66, 67, 16, 16])
        self.assertGreater(steady['settled']['end_pct'], steady['recheck']['end_pct'])
        self.assertEqual([runs[thermal_margin.EDGE][m]['over_s'] for m in thermal_settle.TRACED],
                         [72.2, 72.2, 72.2, 0])
        for key in (thermal_margin.CASES[0], thermal_margin.STALL):
            self.assertEqual(runs[key]['settled']['over_s'], 0)
        self.assertGreater(runs[thermal_settle.LOW]['settled']['over_s'], 0)
        for broken in (lines[:-1], lines + lines[-1:], [lines[0], lines[2], lines[1], *lines[3:]]):
            with self.assertRaises(ValueError):
                thermal_settle.collect(broken, lambda: keys)
        for col, value in [(6, 'nan'), (11, '6'), (12, '1'), (17, 'low')]:
            row = lines[-1].split(',')
            row[col] = value
            with self.assertRaises(ValueError):
                thermal_settle.collect([*lines[:-1], ','.join(row)], lambda: keys)

    def test_settle_trace(self):
        keys = [key for key in thermal_settle.grid() if key in thermal_settle.CASES]
        self.assertEqual(len({(k[0], k[4]) for k in keys}), len(thermal_settle.CASES))
        data = subprocess.check_output([loop, '--settle', '--cases', *map(','.join, keys)], text=True)
        runs = thermal_settle.collect(io.StringIO(data), lambda: keys)
        trace = subprocess.check_output([loop, '--settle-trace'], text=True)
        points = thermal_settle.read_trace(io.StringIO(trace), runs)
        self.assertEqual(len(points), 36)
        for m in thermal_settle.TRACED:
            self.assertEqual(points[thermal_settle.STEADY, m][771][2], 1450)
            stall = points[thermal_margin.STALL, m]
            self.assertEqual((stall[165][3], stall[173][2]), (5, 3075))
            self.assertEqual(points[thermal_margin.EDGE, m][123][2], 2800)
        self.assertEqual(points[thermal_settle.STEADY, 'settled'][1241][2], 1650)
        self.assertLess(points[thermal_margin.EDGE, 'settled'][3840][0], 43)
        self.assertGreater(points[thermal_margin.EDGE, 'recheck'][3840][0], 43)
        for key in (thermal_settle.PULSE_LOW, thermal_settle.STAGGERED):
            self.assertEqual(runs[key]['recheck']['over_s'], 0)
            self.assertGreater(runs[key]['quiet']['over_s'], 0)
            self.assertGreater(runs[key]['settled']['over_s'], 0)
        old, new = (points[thermal_settle.LATE_RAMP, m] for m in ('recheck', 'settled'))
        self.assertLess(new[3183][2], old[3183][2])
        self.assertGreater(new[3663][2], old[3663][2])
        self.assertTrue(all(p[1] is None and p[2] == new[3687][2] for p in new[3688:3695]))
        # Check malformed prefixes fail for the intended reason, not just EOF.
        prefix = trace[:trace.index('pulse,edge_fail,')].splitlines()
        for index, column, bad, error in [(0, 6, '11000', 'summary mismatch'), (0, 3, '1', 'missing'),
                                           (7200+166, 5, '40.0', 'invalid point'),
                                           (7200+166, 6, '5000', 'during gap'),
                                           (7200+173, 6, '5200', 'first good poll')]:
            rows = prefix.copy()
            point = rows[index+1].split(',')
            point[column] = bad
            rows[index+1] = ','.join(point)
            with self.subTest(index=index, column=column), self.assertRaisesRegex(ValueError, error):
                thermal_settle.read_trace(rows, runs)

    def test_return_pairs(self):
        old = set(thermal_settle.grid())
        fresh = set(thermal_return.validation())
        self.assertEqual((len(fresh), len(old | fresh)), (256, 2864))
        for col in (1, 2, 3, 4):
            self.assertFalse({k[col] for k in old} & {k[col] for k in fresh})
        wanted = {*thermal_return.CASES, thermal_return.MIXED, thermal_margin.CASES[0],
                  ('stress', '110', '42', '48', 'mixed', 'normal')}
        keys = [key for key in thermal_return.grid() if key in wanted]
        self.assertEqual(len(keys), len(wanted))
        rows = self.paired('--return', keys, thermal_return.METHODS)
        out = io.StringIO()
        writer = csv.DictWriter(out, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
        lines = out.getvalue().splitlines()
        runs = thermal_return.collect(lines, lambda: keys)
        for key in (thermal_settle.PULSE_LOW, thermal_settle.STAGGERED):
            self.assertGreater(runs[key]['settled']['over_s'], 0)
            self.assertTrue(all(runs[key][m]['over_s'] == 0 for m in ('anchor_only', 'full_cut', 'brake')))
        for key in (thermal_settle.LATE_RAMP, thermal_return.LATE_FAIL, thermal_return.MIXED):
            g = runs[key]
            self.assertLess(g['recheck']['over_s'], g['brake']['over_s'])
            self.assertLess(g['brake']['over_s'], g['full_cut']['over_s'])
        for key in (thermal_margin.STALL, thermal_margin.EDGE, thermal_return.LONG, thermal_margin.CASES[0]):
            self.assertEqual(runs[key]['brake']['over_s'], 0)
        steady = runs[thermal_settle.STEADY]
        self.assertLess(steady['brake']['edits'], steady['recheck']['edits'])
        self.assertLess(steady['brake']['end_pct'], steady['refill']['end_pct'])
        self.assertGreater(steady['refill']['peak_C'], steady['brake']['peak_C'])
        self.assertGreater(runs[thermal_settle.LOW]['brake']['over_s'], 0)
        for key in (thermal_return.MISSED, thermal_return.ADDED):
            self.assertEqual(runs[key]['settled']['over_s'], 0)
            self.assertGreater(runs[key]['brake']['over_s'], 0)
        self.assertEqual(runs[thermal_return.ADDED]['full_cut']['over_s'], 0)
        self.assertGreater(runs[thermal_return.MISSED]['full_cut']['over_s'], 0)
        for broken in (lines[:-1], lines + lines[-1:], [lines[0], lines[2], lines[1], *lines[3:]]):
            with self.assertRaises(ValueError):
                thermal_return.collect(broken, lambda: keys)
        for col, value in [(7, 'nan'), (11, '7'), (12, '1'), (17, 'low')]:
            row = lines[-1].split(',')
            row[col] = value
            with self.assertRaises(ValueError):
                thermal_return.collect([*lines[:-1], ','.join(row)], lambda: keys)

    def test_return_trace(self):
        keys = [key for key in thermal_return.grid() if key in thermal_return.CASES]
        self.assertEqual(len({(k[0], k[4]) for k in keys}), len(thermal_return.CASES))
        data = subprocess.check_output([loop, '--return', '--cases', *map(','.join, keys)], text=True)
        runs = thermal_return.collect(io.StringIO(data), lambda: keys)
        with subprocess.Popen([loop, '--return-trace'], stdout=subprocess.PIPE, text=True) as proc:
            points = thermal_return.read_trace(proc.stdout, runs)
            self.assertEqual(proc.wait(), 0)
        self.assertEqual(len(points), 90)
        for m in thermal_return.TRACED:
            stall = points[thermal_margin.STALL, m]
            self.assertEqual((stall[165][3], stall[173][2]), (5, 3075))
            self.assertEqual(points[thermal_margin.EDGE, m][123][2], 2800)
        for key, sec, target in [(thermal_settle.PULSE_LOW, 1881, 1600), (thermal_settle.STAGGERED, 1599, 1100),
                                 (thermal_settle.STEADY, 1241, 1400)]:
            self.assertEqual(points[key, 'brake'][sec][2], target)
            self.assertEqual(points[key, 'settled'][sec][2], target+250)
        before, after = (points[thermal_settle.LATE_RAMP, m] for m in ('full_cut', 'brake'))
        self.assertEqual(before[:3683], after[:3683])
        self.assertEqual((before[3683][2], after[3683][2]), (2100, 1750))
        self.assertTrue(all(p[1] is None and p[2] == 1750 for p in after[3688:3695]))
        self.assertLess(after[4069][0], 43)
        self.assertGreater(before[4069][0], 43)
        with self.assertRaisesRegex(ValueError, 'invalid point'):
            thermal_return.read_trace(['profile,clock,method,t_s,cell_C,sensor_C,target_mA,peak_C,over_ms,timeout_s',
                                       'steady,regular,recheck,0,39.0,,12000,39.1,0,0'], runs)

    def test_glide_pairs(self):
        old = set(thermal_return.grid())
        fresh = set(thermal_glide.validation())
        self.assertEqual((len(fresh), len(old | fresh)), (256, 3120))
        for col in (1, 2, 3, 4):
            self.assertFalse({k[col] for k in old} & {k[col] for k in fresh})
        # Freeze all six new crossings and the two largest holdout regressions.
        regressions = {
            thermal_glide.ADDED: (0, 219.2),
            ('pulse', '98', '41', '45', 'edge_fail', 'wander_noise'): (0, 182.4),
            ('pulse', '138', '41', '45', 'edge_stall', 'wander_noise'): (0, 34.8),
            ('pulse', '132', '31', '37', 'late_stall', 'wander_noise'): (0, 161.7),
            ('pulse', '97', '45', '41', 'return_stall', 'wander_noise'): (0, 63.3),
            ('pulse', '128', '32', '77', 'return_stall', 'wander_noise'): (0, 133.1),
            ('ramp', '133', '47', '39', 'glide_fail', 'wander_fresh'): (112.7, 454.2),
            ('ramp', '93', '33', '79', 'glide_stall', 'wander_fresh'): (1256.7, 1464.3),
        }
        wanted = {*thermal_glide.CASES, *regressions, thermal_return.MIXED,
                  ('stress', '110', '42', '48', 'mixed', 'normal')}
        keys = [k for k in thermal_glide.grid() if k in wanted]
        self.assertEqual(len(keys), len(wanted))
        rows = self.paired('--glide', keys, thermal_glide.METHODS)
        out = io.StringIO()
        writer = csv.DictWriter(out, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
        lines = out.getvalue().splitlines()
        runs = thermal_glide.collect(lines, lambda: keys)
        for key, expected in regressions.items():
            with self.subTest(key=key):
                group = runs[key]
                self.assertEqual((group['brake']['over_s'], group['filtered']['over_s']), expected)
                self.assertEqual(group['brake'], group['pause_only'])
                self.assertEqual(group['filtered'], group['full_cut'])
        for key, expected in [
                (thermal_return.ADDED, [0, 97.2, 0, 97.2, 0, 0, 0]),
                (thermal_return.WORST, [120.5, 445, 120.5, 445, 120.5, 120.5, 120.5]),
                (thermal_glide.ADDED, [219.2, 0, 219.2, 0, 219.2, 219.2, 219.2]),
                (thermal_margin.EDGE, [0, 0, 120.1, 0, 0, 47.9, 0]),
                (thermal_settle.LATE_RAMP, [1426, 1426, 1359.3, 1359.3, 1359.3, 1359.3, 1359.3])]:
            self.assertEqual([runs[key][m]['over_s'] for m in thermal_glide.TRACED], expected)
        steady = runs[thermal_settle.STEADY]
        self.assertGreater(steady['probe']['end_pct'], steady['filtered']['end_pct'])
        self.assertGreater(steady['probe']['edits'], steady['filtered']['edits'])
        for broken in (lines[:-1], lines+lines[-1:], [lines[0], lines[2], lines[1], *lines[3:]]):
            with self.assertRaises(ValueError):
                thermal_glide.collect(broken, lambda: keys)
        for col, value in [(8, 'nan'), (11, '7'), (12, '1'), (17, 'wander_noise')]:
            row = lines[-1].split(',')
            row[col] = value
            with self.assertRaises(ValueError):
                thermal_glide.collect([*lines[:-1], ','.join(row)], lambda: keys)

    def test_glide_trace(self):
        keys = [k for k in thermal_glide.grid() if k in thermal_glide.CASES]
        self.assertEqual(len(keys), len(thermal_glide.CASES))
        data = subprocess.check_output([loop, '--glide', '--cases', *map(','.join, keys)], text=True)
        runs = thermal_glide.collect(io.StringIO(data), lambda: keys)
        with subprocess.Popen([loop, '--glide-trace'], stdout=subprocess.PIPE, text=True) as proc:
            points = thermal_glide.read_trace(proc.stdout, runs)
            self.assertEqual(proc.wait(), 0)
        self.assertEqual(len(points), len(keys)*len(thermal_glide.TRACED))
        for m in thermal_glide.TRACED:
            stall = points[thermal_margin.STALL, m]
            self.assertEqual((stall[165][3], stall[173][2]), (5, 3075))
            for key in (thermal_glide.FAIL, thermal_glide.STALL):
                pts = points[key, m]
                self.assertEqual(pts[-1][6], runs[key][m]['end_pct'])
                self.assertTrue(all(pts[t][1] is None and pts[t][5] > 0 for t in range(143, 148)))
        old, new = (points[thermal_return.ADDED, m] for m in ('brake', 'filtered'))
        self.assertEqual(old[:1088], new[:1088])
        self.assertEqual((old[1088][2], new[1088][2]), (2400, 2800))
        self.assertGreater(old[3837][0], 43)
        self.assertLess(new[3837][0], 43)
        cycles = thermal_glide.cycles(new)
        self.assertEqual(len(cycles), 4)
        self.assertEqual(sum(c[2] for c in cycles), runs[thermal_return.ADDED]['filtered']['edits'])
        self.assertAlmostEqual(sum(c[3] for c in cycles), new[-1][6]-15)
        late = points[thermal_settle.LATE_RAMP, 'filtered']
        self.assertEqual((late[3682][2], late[3683][2]), (2100, 1750))
        header = ('profile,clock,method,t_s,cell_C,sensor_C,target_mA,peak_C,over_ms,timeout_s,'
                  'joule_J,end_pct,cell_J_K,mOhm,lag_s,sensor')
        row = 'steady,regular,full_cut,0,39,39,12000,39.1,0,0,'
        with self.assertRaisesRegex(ValueError, 'wrong thermal case'):
            thermal_glide.read_trace([header, row+'0.3,15.01,110,42,12,low'], runs)
        for heat, end in [('nan', '15.01'), ('0', '15.01'), ('9', '15.01'), ('.01', '14'), ('.01', 'nan')]:
            with self.assertRaisesRegex(ValueError, 'invalid heat or charge'):
                thermal_glide.read_trace([header, row+f'{heat},{end},110,42,12,normal'], runs)

    def test_qualification(self):
        q = thermal_qualify
        keys = list(q.grid())
        self.assertEqual(len(keys), len(set(keys)))
        self.assertEqual(len(keys), 3312)
        self.assertEqual(keys[:3120], list(thermal_glide.grid()))
        selected = [('train', '110', '42', '48', 'burst', 'normal'), thermal_glide.ADDED,
                    *list(q.channels())[::32], *list(q.channels())[31::32]]
        subset = [k for k in keys if k in selected]
        self.assertEqual(len(subset), 14)
        rows = self.paired('--qualify', subset, q.METHODS)
        stream = io.StringIO()
        writer = csv.DictWriter(stream, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
        lines = stream.getvalue().splitlines()
        runs = q.collect(lines, lambda: subset)
        for candidate in q.CANDIDATES:
            self.assertFalse(q.assess(runs, 'brake', candidate)[0])
            self.assertTrue(all(g[candidate]['up_on_resume'] == 0 for g in runs.values()))
        self.assertEqual([runs[thermal_glide.ADDED][m]['over_s'] for m in ('brake', *q.CANDIDATES)],
                         [0, 953.6, 417.4])
        self.assertEqual([runs[subset[0]][m]['over_s'] for m in ('brake', *q.CANDIDATES)],
                         [0, 2186.8, 2186.8])
        # A cooler average cannot offset a new crossing or any higher peak.
        pair = {0: runs[thermal_glide.ADDED]}
        base = pair[0]['brake']
        for field, value in [('over_s', 0.1), ('peak_C', base['peak_C']+0.00001), ('up_on_resume', 1)]:
            pair[0]['trend'] = dict(base, **{field: value})
            self.assertFalse(q.assess(pair, 'brake', 'trend')[0])
        for bad in (lines[:-1], lines+lines[-1:], [lines[0], lines[2], lines[1], *lines[3:]]):
            with self.assertRaises(ValueError):
                q.collect(bad, lambda: subset)
        for column, value in [(6, 'nan'), (7, '-0.1'), (11, '0'), (12, '7'), (17, 'normal')]:
            row = lines[-1].split(',')
            row[column] = value
            with self.assertRaises(ValueError):
                q.collect([*lines[:-1], ','.join(row)], lambda: subset)

    def test_reserve(self):
        q = thermal_qualify
        ramp = [('ramp', '85', '42', '12', mode, 'normal') for mode in ('stall', 'mixed')]
        holdout = [('holdout', '90', r, '16', mode, 'normal') for r in ('36', '46')
                   for mode in ('regular', 'drift')]
        train = ('train', '110', '42', '48', 'burst', 'normal')
        wireless = ('wireless_game', '96', '48', '35', 'q_stall', 'clean')
        regressions = ramp + holdout + [wireless]
        selected = regressions + [train, thermal_glide.ADDED, *list(q.channels())[::32]]
        subset = [k for k in q.grid() if k in selected]
        self.assertEqual(len(subset), len(selected))
        rows = self.paired('--reserve', subset, q.RESERVE)
        stream = io.StringIO()
        writer = csv.DictWriter(stream, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
        lines = stream.getvalue().splitlines()
        runs = q.collect(lines, lambda: subset, q.RESERVE)
        for k in regressions:
            self.assertGreater(runs[k]['brake']['peak_C'], runs[k]['engine']['peak_C'])
        for _, group, base in q.comparisons(runs):
            if group:
                self.assertTrue(q.assess(group, base, 'reserve')[0])
        for k in (train, thermal_glide.ADDED):
            self.assertEqual(runs[k]['reserve']['over_s'], 0)
            self.assertLess(runs[k]['reserve']['peak_C'], 43)
        for invalid in (lines[:-1], lines + lines[-1:], [lines[0], lines[2], lines[1], *lines[3:]]):
            with self.assertRaises(ValueError):
                q.collect(invalid, lambda: subset, q.RESERVE)
        with self.assertRaises(ValueError):
            q.collect(lines, lambda: subset)

    def test_invalid_selection_and_budget(self):
        edge = ','.join(thermal_margin.EDGE)
        for args in (['--margin', '--cases'], ['--margin', '--cases', 'bad'],
                     ['--margin', '--cases', edge, edge], ['--smoke', '--cases', edge],
                     ['--glide', '--cases', edge, edge], ['--glide-trace', '--cases', edge],
                     ['--glide', '--solo', '--cases', 'pulse,133,33,39,glide_fail,wander_noise']):
            with self.subTest(args=args):
                self.assertEqual(subprocess.run([loop, *args], capture_output=True).returncode, 2)
        for value in ('', '0', '101', '25x'):
            result = subprocess.run([loop, '--margin', '--cases', edge], capture_output=True,
                                    env=dict(os.environ, TIDE_SIM_CPU=value))
            self.assertEqual((result.returncode, result.stdout), (2, b''))

    @unittest.skipUnless(hasattr(sys, 'getandroidapilevel'), 'Android host only')
    def test_android_queue(self):
        import fcntl
        import select
        from tempfile import TemporaryDirectory

        with TemporaryDirectory(dir=os.environ['TMPDIR']) as tmp:
            env = dict(os.environ, TMPDIR=tmp, TIDE_SIM_CPU='50')
            cmd = [loop, '--adaptive', '--cases', 'pulse,85,24,12,stall']
            with open(os.path.join(tmp, 'tide-thermal.lock'), 'wb') as lock:
                fcntl.flock(lock, fcntl.LOCK_EX)
                with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env) as proc:
                    try:
                        self.assertTrue(select.select([proc.stderr], [], [], 5)[0])
                        self.assertIn(b'waiting', proc.stderr.readline())
                        self.assertIsNone(proc.poll())
                        self.assertFalse(select.select([proc.stdout], [], [], 0)[0])
                    finally:
                        fcntl.flock(lock, fcntl.LOCK_UN)
                    output, _ = proc.communicate(timeout=30)
                    self.assertEqual(proc.returncode, 0)
                # Completion releases the lock, even though the file remains.
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                fcntl.flock(lock, fcntl.LOCK_UN)
            self.assertEqual(output, subprocess.check_output(cmd, env=dict(env, TIDE_SIM_CPU='25')))


class DynamicTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        text = subprocess.check_output([loop, '--smoke'], text=True)
        cls.records = collect(io.StringIO(text), smoke=True)
        cls.first = list(islice(csv.reader(io.StringIO(text)), 1, 201))

    def run_for(self, clock, mode=1, profile='pulse'):
        return self.records[f'{profile}-110-42-48-{clock}'][mode]

    def test_time_not_row_count(self):
        for clock in CLOCKS:
            stats = self.run_for(clock)['stats']
            self.assertEqual(stats['samples'], dict(regular=7200, jitter=7200, drift=6858,
                                                   stall=7137, failure=7137, mixed=6798)[clock])
        self.assertEqual(self.run_for('regular')['stats']['ready_s'], 7159)
        self.assertEqual(self.run_for('drift')['stats']['ready_s'], 7157.9)
        self.assertEqual(self.run_for('stall')['stats']['missing_s'], 63)
        self.assertEqual(self.run_for('mixed')['stats']['missing_s'], 63)
        self.assertNotEqual(self.run_for('regular')['points'], self.run_for('jitter')['points'])

    def test_sensor_absence_and_rewarm(self):
        for clock, state, delay in [('stall', 'skipped', 41), ('failure', 'failed', 40)]:
            run = self.run_for(clock)
            self.assertEqual(run['gaps'][0], [70000, 75000, state, delay*1000])
            self.assertEqual(run['stats']['recovered'], 5)
            pts = {row[0]: row for row in run['points']}
            self.assertEqual(list(pts)[:181], list(range(181)))
            for t in range(70, 75):
                self.assertIsNone(pts[t][2])
                self.assertEqual(pts[t][5:], [pts[69][5], state])
            self.assertGreater(pts[75][1], pts[70][1])
            self.assertEqual(pts[75][-1], 'paused' if clock == 'stall' else 'warming')
            self.assertEqual(pts[74+delay][-1], 'warming')
            self.assertEqual(pts[75+delay][-1], 'ready')

    def test_mixed_clock_matches_slow_control(self):
        mixed = self.run_for('mixed')
        self.assertEqual([g[2] for g in mixed['gaps']], ['skipped', 'failed', 'skipped', 'failed', 'skipped'])
        self.assertEqual([p[:5] for p in mixed['points'] if p[0] < 70],
                         [p[:5] for p in self.run_for('drift')['points'] if p[0] < 70])
        self.assertTrue(all(39000 <= g[3] <= 48000 for g in mixed['gaps']))

    def test_control_and_physics(self):
        base, tide = (self.run_for('regular', i)['points'] for i in (0, 1))
        self.assertEqual(base[:41], tide[:41])
        self.assertEqual(base[1][3], 4.)
        self.assertEqual(base[59][4], .9)
        self.assertEqual(base[60][4], 2.9)
        self.assertEqual(base[150][4], .9)
        self.assertLess(tide[69][5], base[69][5])
        self.assertTrue(any(p[1] > 43 and p[2] < 43 for p in base[:180]))

    def test_hard_stop_held_through_gap(self):
        for mode in (0, 1):
            for clock in CLOCKS:
                run = self.run_for(clock, mode, 'stress')
                self.assertGreater(run['stats']['stop_s'], 0)
                self.assertTrue(any(p[2] is not None and p[2] >= 47 for p in run['points']))
                self.assertTrue(all(p[5] == 0 for p in run['points'] if p[2] is not None and p[2] >= 47))
                if run['gaps']:
                    self.assertTrue(any(p[2] is None and p[5] == 0 for p in run['points']))
                    self.assertLess(run['stats']['recovered'], 5)

    def test_reject_broken_inputs(self):
        # End a malformed prefix with a sentinel: rejection must precede EOF.
        for idx, col, bad in [(0, 6, '1000'), (0, 7, '110'), (1, 7, '0'), (1, 11, ''),
                              (1, 11, '47'), (1, 14, '13000'), (1, 16, '14'),
                              (2, 17, 'skipped'), (42, 18, '500'), (4, 19, '1500')]:
            rows = [r[:] for r in self.first[:idx+1]]
            rows[-1][col] = bad
            with self.subTest(idx=idx, col=col), self.assertRaises(AssertionError):
                analyze(rows[0][:6], [*rows, None])
        with self.assertRaises(AssertionError):
            collect(io.StringIO('wrong,header\n'))
        with self.assertRaises(AssertionError):
            analyze(self.first[0][:6], self.first)

    def test_adaptive_pairs(self):
        text = subprocess.check_output([loop, '--adaptive'], text=True)
        runs = thermal_adaptive.collect(io.StringIO(text))
        self.assertEqual(len(runs), 750)
        self.assertTrue(any(g['early_only']['timeout5'] for g in runs.values()))
        self.assertTrue(any(g['adaptive']['timeout20'] for g in runs.values()))
        self.assertTrue(any(g['early_only']['over_s'] != g['timeout10']['over_s'] for g in runs.values()))
        lines = text.splitlines()
        for bad in (lines[:-1], lines + lines[:1], lines[:1] + lines[2:],
                    text.replace(',early_only,', ',timeout10,', 1).splitlines()):
            with self.assertRaises(AssertionError):
                thermal_adaptive.collect(bad)

    def test_inertia_pairs(self):
        lines = subprocess.check_output([loop, '--inertia'], text=True).splitlines()
        runs = thermal_inertia.collect(lines)
        self.assertEqual(len(runs), 708)
        case = runs[thermal_inertia.CASE]
        self.assertGreater(case['early_only']['over_s'], 0)
        self.assertGreater(case['heat']['vetoes'], 0)
        self.assertEqual(case['wait']['over_s'], 0)
        self.assertEqual(case['combined'], case['wait'])
        self.assertLess(case['combined']['end_pct'], case['early_only']['end_pct'])
        text = subprocess.check_output([loop, '--inertia-trace'], text=True)
        traces = thermal_inertia.read_traces(io.StringIO(text), runs)
        key = thermal_inertia.COUNTER
        self.assertEqual(traces[key, 'early_only'][641][1], 1000)
        self.assertEqual({ma for _, ma in traces[key, 'combined'][241:]}, {1150})
        with self.assertRaises(ValueError):
            thermal_inertia.read_traces(io.StringIO(text.replace(',12000,', ',11000,', 1)), runs)
        for bad in (lines[:-1], lines + lines[-1:], lines[:1] + lines[2:]):
            with self.assertRaises(ValueError):
                thermal_inertia.collect(bad)
        for col, value in [(6, 'nan'), (12, '1'), (15, '1')]:
            row = lines[1].split(',')
            row[col] = value
            with self.assertRaises(ValueError):
                thermal_inertia.collect([lines[0], ','.join(row), *lines[2:]])

    def test_steps_pairs(self):
        lines = subprocess.check_output([loop, '--steps'], text=True).splitlines()
        runs = thermal_steps.collect(lines)
        self.assertEqual(len(runs), 816)
        self.assertEqual(len(thermal_steps.regressions(runs)), 29)
        key = thermal_inertia.COUNTER
        self.assertLess(runs[key]['floor']['over_s'], runs[key]['combined']['over_s'])
        self.assertLess(runs[key]['hysteresis']['relaxations'], runs[key]['floor']['relaxations'])
        case = runs[thermal_inertia.CASE]
        self.assertLess(case['paced']['peak_C'], case['hysteresis']['peak_C'])
        text = subprocess.check_output([loop, '--steps-trace'], text=True)
        traces = thermal_inertia.read_traces(io.StringIO(text), runs, thermal_steps.PAIR)
        self.assertEqual(traces[key, 'paced'][360][1], 1150)
        self.assertEqual(traces[key, 'paced'][361][1], 1000)
        self.assertEqual(traces[key, 'combined'][361][1], 1150)
        for bad in (lines[:-1], lines + lines[-1:], lines[:3] + lines[4:]):
            with self.assertRaises(ValueError):
                thermal_steps.collect(bad)

    def test_balance_pairs(self):
        lines = subprocess.check_output([loop, '--balance'], text=True).splitlines()
        runs = thermal_balance.collect(lines)
        self.assertEqual(len(runs), 1584)
        case = runs[thermal_balance.CASE]
        self.assertGreater(case['paced']['over_s'], 0)
        self.assertEqual(case['plateau']['over_s'], 0)
        self.assertEqual(case['balanced']['over_s'], 0)
        base = ('pulse', '100', '27', '72', 'long_fail')
        for sensor in thermal_balance.SENSORS:
            self.assertEqual(runs[(*base, sensor)]['paced']['resumes'], 2)
        self.assertNotEqual(runs[(*base, 'clean')], runs[(*base, 'low_noise')])
        text = subprocess.check_output([loop, '--balance-trace'], text=True)
        traces = thermal_balance.read_trace(io.StringIO(text), runs)
        self.assertEqual(len(traces['paced']), 6858)
        for method, ma in [('paced', 2100), ('balanced', 2000)]:
            self.assertEqual(next(p[3] for p in traces[method] if p[0] == 953), ma)
        with self.assertRaises(ValueError):
            thermal_balance.read_trace(io.StringIO(text.replace(',0,1100,', ',0,1000,', 1)), runs)
        for bad in (lines[:-1], lines + lines[-1:], lines[:-1]+[lines[-1].replace('high_noise', 'low')]):
            with self.assertRaises(ValueError):
                thermal_balance.collect(bad)

    def test_margin_pairs(self):
        lines = subprocess.check_output([loop, '--margin'], text=True).splitlines()
        runs = thermal_margin.collect(lines)
        self.assertEqual(len(runs), 2352)
        self.assertEqual(len(set(thermal_margin.validation())), 512)
        self.assertEqual(len(set(thermal_margin.cross_check())), 256)
        key = thermal_margin.STALL
        self.assertGreater(runs[key]['efficient']['over_s'], 0)
        self.assertEqual(runs[key]['recheck']['over_s'], 0)
        self.assertEqual(runs[thermal_margin.CASES[0]]['recheck']['over_s'], 0)
        base = ('pulse', '98', '29', '90', 'edge_fail')
        self.assertNotEqual(runs[(*base, 'wander')], runs[(*base, 'clean')])
        self.assertNotEqual(runs[(*base, 'wander_noise')], runs[(*base, 'wander')])
        text = subprocess.check_output([loop, '--margin-trace'], text=True)
        traces = thermal_margin.read_trace(io.StringIO(text), runs)
        edge = thermal_margin.EDGE
        self.assertEqual(traces[edge, 'efficient'][123][2], 4600)
        self.assertEqual(traces[edge, 'recheck'][123][2], 2800)
        self.assertLess(traces[edge, 'efficient'][3840][0], 43)
        self.assertGreater(traces[edge, 'recheck'][3840][0], 43)
        for method, timeout, ma in [('plateau', 5, 3575), ('efficient', 10, 5150), ('recheck', 5, 3075)]:
            pts = traces[key, method]
            self.assertEqual(pts[165][3], timeout)
            self.assertTrue(all(p[1] is None for p in pts[166:173]))
            self.assertEqual(pts[173][2], ma)
        for bad in (lines[:-1], lines + lines[-1:], lines[:7] + lines[8:]):
            with self.assertRaises(ValueError):
                thermal_margin.collect(bad)
        with self.assertRaises(ValueError):
            thermal_margin.read_trace(io.StringIO(text.replace(',,', ',40.0,', 1)), runs)

    def test_summary_missing_is_not_zero(self):
        out = io.StringIO()
        write_summary(out, self.records)
        header, *rows = csv.reader(out.getvalue().splitlines())
        self.assertEqual(len(rows), 24)
        self.assertEqual(len({tuple(row[:6]) for row in rows}), len(rows))
        for row in rows:
            self.assertEqual(len(row), len(header))
            self.assertLessEqual(float(row[7]), END/1000)
            if row[4] == 'regular':
                self.assertEqual(row[-5:], ['']*5)
            if row[4] == 'failure' and row[0] == 'pulse':
                self.assertEqual(row[-5:], ['40000']*5)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--loop', default=loop)
    parser.add_argument('--quick', action='store_true', help='only compare selected cases with independent runs')
    args = parser.parse_args()
    loop = args.loop
    unittest.main(argv=[__file__], defaultTest='FocusedTests' if args.quick else None)
