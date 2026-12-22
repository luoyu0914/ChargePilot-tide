import io
import json
import unittest
from thermal_profile import evaluate, profile


def history(points):
    rows = ['ts,temp_c,current_ma,soc,src,state,scene']
    for t, temp, ma, scene in points:
        rows.append(f'{1700000000+t},{temp},{ma},40,wired,thermal,{scene}')
    return profile(io.StringIO('\n'.join(rows)))


def session(n, start=1700000000, ma=2100, rise=0, change=None):
    rows = ['ts,temp_c,current_ma,soc,src,state,scene,shadow_state,control,external_hint']
    for i in range(n):
        temp = 38.4 + (rise if i % 61 == 60 else 0)
        row = f'{start+i},{temp},{ma},40,wired,thermal,idle,ready,observe,0'
        rows.append(change(row) if change and i == 30 else row)
    return io.StringIO('\n'.join(rows))


class TestProfile(unittest.TestCase):
    def test_separate_session(self):
        baseline = session(305)
        result = evaluate(baseline, session(122, start=1700010000, rise=.3))
        self.assertEqual((result['reference_groups'], result['matched_windows']), (1, 2))
        match, = result['matches']
        self.assertEqual((match['reference_windows'], match['delta_C_per_min']), (5, .3))
        self.assertEqual(match['stable_windows'], 0)
        self.assertTrue(result['advisory_only'])
        self.assertNotIn('17000', json.dumps(result))

    def test_no_fitting_on_held_out_session(self):
        for baseline in [session(304), session(305, ma=2700), session(305, rise=.2)]:
            later = session(610, start=1700010000)
            self.assertEqual(evaluate(baseline, later)['matched_windows'], 0)

    def test_refuse_reused_samples(self):
        for offset in (-500, 0, 304):
            with self.assertRaises(ValueError):
                evaluate(session(305), session(61, start=1700000000+offset))

    def test_only_reliable_windows(self):
        for old, new in [('ready', 'paused'), ('observe,0', 'observe,1'), ('observe', 'active'),
                         ('idle', 'game'), ('38.4', '41.0'), ('thermal', 'hard_cutoff')]:
            samples = session(61, change=lambda s: s.replace(old, new))
            self.assertFalse(profile(samples, ready_only=True)['bins'])
        with self.assertRaises(ValueError):
            profile(io.StringIO('ts,temp_c,current_ma,soc,src,state\n'), ready_only=True)

    def test_sustained(self):
        data = history((i, 39, 2200, 'screen') for i in range(305))
        self.assertEqual(data['bins'][0]['stable_5min_blocks'], 1)
        self.assertTrue(data['advisory_only'])

    def test_inertia(self):
        data = history((i, 38 + max(0, 10-abs(i-70))/10,
                        3000 if i < 60 else 2000, 'game') for i in range(101))
        self.assertEqual(data['after_drop'][0]['median_peak_delay_s'], 10)
        self.assertEqual(data['after_drop'][0]['median_rise_C'], 1)

    def test_gaps(self):
        points = [(i, 40, 2000, 'idle') for i in range(100) if i != 45]
        self.assertFalse(history(points)['bins'])
        points.insert(45, (45, 40, '', 'idle'))
        self.assertFalse(history(points)['bins'])
        points[45] = (45, 40, 2000, 'game')
        self.assertFalse(history(points)['bins'])

    def test_break_at_window_boundary(self):
        data = history((i+i//61, 39, 2200, 'screen') for i in range(305))
        self.assertEqual(data['bins'][0]['stable_5min_blocks'], 0)
        self.assertEqual(data['breaks'], 4)

    def test_private(self):
        data = history((i, 40, 1000, 'private.app') for i in range(61))
        self.assertNotIn('private.app', json.dumps(data))
        self.assertNotIn('1700000000', json.dumps(data))
        self.assertEqual(data['bins'][0]['scene'], 'unknown')

    def test_short_drop(self):
        data = history((i, 38, 500 if i == 10 else 2000, '') for i in range(61))
        self.assertFalse(data['after_drop'])


if __name__ == '__main__':
    unittest.main()
