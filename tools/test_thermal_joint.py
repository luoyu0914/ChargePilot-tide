import io
import json
import unittest
from thermal_joint import HEADER, compare


def samples(count=6):
    for i in range(61*count):
        n, t = divmod(i, 61)
        cpu = 52 + (min(max(t-4, 0), 12)/4 if n%2 else 0)
        temp = 38.5 + (.3 if n%2 and t >= 56 else 0)
        yield (f'{1700000000+i},{temp:.1f},39,40,1750,2000,50,game_cap,wired,7000,4000,hold,0,'
               f'observe,interactive,game,ready,1750,0,0,{int(n%2 and t==30)},{cpu:.1f}')


def analyze(rows):
    return compare(io.StringIO(','.join(HEADER)+'\n'+'\n'.join(rows)+'\n'))


class TestJoint(unittest.TestCase):
    def test_comparable(self):
        data = analyze(samples())
        g, = data['groups']
        self.assertTrue(data['advisory_only'])
        self.assertEqual((data['windows'], g['difference_C']), (6, .3))
        self.assertEqual((g['rising']['windows'], g['rising']['hint_windows']), (3, 3))
        self.assertEqual(g['flat']['median_battery_change_C'], 0)
        self.assertNotIn('1700000000', json.dumps(data))
        self.assertIsNone(analyze(samples(5))['groups'][0]['difference_C'])

    def test_separate_groups(self):
        for old, new in [('wired','wireless'), ('observe','active'), (',40,',',41,'),
                         ('1750','2250'), ('38.', '40.')]:
            rows = [r.replace(old, new) if i//61%2 else r for i,r in enumerate(samples())]
            groups = analyze(rows)['groups']
            self.assertEqual(len(groups), 2)
            self.assertTrue(all(g['difference_C'] is None for g in groups))

    def test_breaks(self):
        for old, new in [('1700000020','1700000019'), ('wired','wireless'), ('observe','active'),
                         ('38.5','39.6'), ('game_cap', 'hard_cutoff'), ('ready','paused'),
                         ('interactive','idle'), (',1750,2000',',0,2000'), ('game','private.app')]:
            rows = list(samples(1))
            rows[20] = rows[20].replace(old, new)
            data = analyze(rows)
            self.assertEqual(data['windows'], 0)
            self.assertNotIn('private.app', json.dumps(data))

    def test_missing_and_outliers(self):
        with self.assertRaises(ValueError):
            compare(io.StringIO(','.join(HEADER[:-1])+'\n'))
        for value in ('', 'NaN', 'inf', '-1', '4.9', '130.1', '99999999999999999', '52,0'):
            rows = list(samples(1))
            rows[5] = rows[5].rsplit(',', 1)[0]+','+value
            self.assertEqual(analyze(rows)['skipped'], 1)
            self.assertFalse(analyze(rows)['groups'])

    def test_spike_and_current(self):
        rows = list(samples(1))
        rows[20] = rows[20].replace('52.0','99.0')
        self.assertEqual(analyze(rows)['groups'][0]['flat']['windows'], 1)
        rows[15] = rows[15].replace('1750','1951')
        data = analyze(rows)
        self.assertEqual(data['unstable_current'], 1)
        self.assertFalse(data['groups'])

    def test_no_cpu_or_battery_response(self):
        rows = [r.replace('38.8','38.5') for r in samples()]
        self.assertEqual(analyze(rows)['groups'][0]['difference_C'], 0)
        self.assertFalse(analyze(r.rsplit(',',1)[0]+',' for r in rows)['groups'])


if __name__ == '__main__':
    unittest.main()
