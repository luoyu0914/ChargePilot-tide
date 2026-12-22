"""Exercise only the offline game experiment, without a daemon or HAL."""
import argparse
import csv
import io
import subprocess
import unittest

from thermal_long import game_summary

loop = 'build/thermal_loop'


class GameTrials(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        out = subprocess.check_output([loop, '--game-lead'], text=True)
        cls.csv = out
        rows = list(csv.reader(out.splitlines()))[1:]
        cls.runs = {tuple(r[:5]): r[5:] for r in rows}
        if len(rows) != 378 or len(cls.runs) != len(rows):
            raise AssertionError('expected 9 grids x 14 scene/proxy pairs x 3 holds')
        cls.records = {}
        for scene, r, lag, proxy, hold, _, _, peak, over, end, edits, stops in rows:
            if proxy == 'flat' and hold == '0':
                stats = [float(peak), int(over), float(end), None, int(stops), int(edits)]
                cls.records[f'{scene}-{r}-{lag}'] = [{'stats': stats}]

    def test_report(self):
        summary = game_summary(io.StringIO(self.csv), self.records)
        self.assertEqual(len(summary), 12)
        false, = [s for s in summary if s[:3] == ['game', 'false_rise', 120]]
        self.assertEqual(false[-1], 2)

    def test_report_rejects_unmatched_baseline(self):
        rows = self.csv.splitlines()
        broken = rows[1].split(',')
        broken[7] = '0.0'
        for bad in [rows + [rows[1]], [rows[0], ','.join(broken), *rows[2:]]]:
            with self.assertRaises(AssertionError):
                game_summary(io.StringIO('\n'.join(bad)), self.records)

    def test_baseline_and_missing(self):
        for (scene, r, lag, proxy, hold), result in self.runs.items():
            base = self.runs[scene, r, lag, 'flat', '0']
            if hold == '0' or proxy in ('missing', 'flat'):
                self.assertEqual(result[1:], base[1:])
            if proxy in ('missing', 'flat'):
                self.assertEqual(result[0], '-1')
            self.assertLessEqual(int(result[1]), int(hold))

    def test_causal_onset(self):
        for (scene, r, lag, proxy, hold), result in self.runs.items():
            if proxy not in ('track', 'delayed'):
                continue
            if scene == 'burst':
                self.assertEqual(int(result[0]), 306 if proxy == 'track' else 336)
                if hold == '60':
                    self.assertEqual(result[1], '60')
                    base = self.runs[scene, r, lag, proxy, '0']
                    self.assertLess(float(result[2]), float(base[2]))
                    self.assertLess(float(result[4]), float(base[4]))
            else:
                self.assertEqual(result[:2], ['-1', '0'])

    def test_false_positive_and_cutoff(self):
        for (scene, r, lag, proxy, hold), result in self.runs.items():
            base = self.runs[scene, r, lag, 'flat', '0']
            if scene == 'stress':
                self.assertGreater(int(result[-1]), 0)
                self.assertEqual(result[1:], base[1:])
            if proxy == 'false_rise':
                self.assertEqual(result[0], '306')
                if scene == 'game' and hold != '0':
                    self.assertEqual(result[1], hold)
                    # Feedback can reverse the initial charge loss after release.
                    if r == '40' and lag == '4' and hold == '120':
                        self.assertGreater(float(result[2]), float(base[2]))
                        self.assertGreater(float(result[4]), float(base[4]))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--loop', default=loop)
    loop = parser.parse_args().loop
    unittest.main(argv=['test_thermal_game'])
