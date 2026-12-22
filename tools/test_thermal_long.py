import csv
import io
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from thermal_long import SUITES, analyze, collect, score, write_summary


def samples(current):
    soc = 15.
    for t in range(7200):
        amps = current[t] if t < len(current) else 0
        soc += amps/216
        yield [None]*4 + [t, 39, 38, 39, 40, 3000, 3000, amps, 0, 0, 0, 0, 0, 1, soc, 12, 0]


class TestLongReport(unittest.TestCase):
    def test_score(self):
        self.assertEqual(score(40, 40, 0, 0, 100, 100, 0), 100)
        self.assertEqual(score(41, 40, 3600, 0, 100, 15, 5), 55)
        self.assertEqual(score(45, 40, 7200, 0, 15, 15, 100), 0)

    def test_no_score_after_cutoff(self):
        self.assertIsNone(score(47, 43, 1, 0, 100, 100, 0))
        self.assertIsNone(score(44, 43, 1, 1, 100, 100, 0))

    def test_extra_current_travel(self):
        a = analyze(samples([1, 2, 3, 2, 1]), 5)['stats']
        b = analyze(samples([1, 2, 1, 3, 2]), 5)['stats']
        self.assertAlmostEqual(a[2], b[2])
        self.assertEqual((a[6], a[8]), (5, 0))
        self.assertEqual((b[6], b[8]), (7, 2))
        self.assertGreater(a[10], b[10])

    def test_reject_broken_trace(self):
        row = next(samples([1]))
        for col, value in [(4, 1), (7, 47), (10, 3001), (12, 1), (18, 14)]:
            bad = row.copy()
            bad[col] = value
            with self.assertRaises(AssertionError):
                analyze([bad, None], 5)

    def test_sensor_report_rejects_missing_runs_or_wrong_order(self):
        header = 'case,variant,mOhm,lag_s,t,soc_end,acceptance_A,external_hint\n'
        for suite, (probes, lags, start) in SUITES.items():
            wrong = f'{probes[0]},{start+1},20,{lags[0]},0,15,12,0\n'
            for text in [header, header+wrong]:
                with self.subTest(suite=suite, text=text), self.assertRaises(AssertionError):
                    collect(io.StringIO(text), suite)

    def test_suite_labels_and_empty_missing_values(self):
        run = analyze(samples([1, 2, 3]), 5)
        run['stats'][-1] = None
        labels = ['原策略', '预调', '自适应', '惯性', 'RC.2', 'RC.3', 'RC.4', 'RC.5', 'RC.6', 'RC.7', 'RC.8', 'RC.9']
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / 'comparison.csv'
            for suite, start in [('main', 0), ('sensors', 4), ('holdout', 5),
                                 ('validation', 6), ('lag', 7), ('bias', 8), ('range', 9), ('inertia', 10)]:
                with self.subTest(suite=suite):
                    name, lag = SUITES[suite][0][0], SUITES[suite][1][0]
                    resistance = '22' if suite == 'inertia' else '20'
                    key = f'{name}-{resistance}-{lag}'
                    versions = labels[start:]
                    with self.assertRaises(AssertionError):
                        write_summary(target, {key: [run]*(len(versions)-1)}, suite)
                    write_summary(target, {key: [run]*len(versions)}, suite)
                    with target.open(encoding='utf-8-sig', newline='') as source:
                        header, *rows = csv.reader(source)
                    self.assertEqual(header[0], '高温传感器条件' if start in (4, 5) else '场景')
                    self.assertEqual([r[3] for r in rows], versions)
                    for row in rows:
                        self.assertEqual(row[:3], [name, resistance, str(lag)])
                        self.assertEqual((row[7], row[-1]), ('', ''))
        self.assertEqual(run['stats'][3], 0)

    def test_range_grid(self):
        header = 'case,variant,mOhm,lag_s,t,soc_end,acceptance_A,external_hint\n'
        rows = ''.join(f'hot_low{bias}_range{seed},{v},{r},{lag},0,15,12,0\n'
                       for bias in (2, 3, 4) for seed in (0, 881, 9973)
                       for r in (20, 25, 30, 35, 40, 45) for lag in (11, 29, 47, 56, 65) for v in (9, 10, 11))
        with patch('thermal_long.analyze', return_value={'wall': 43}):
            self.assertEqual(len(collect(io.StringIO(header+rows), 'range')), 270)
            for broken in (rows.replace(',45,', ',46,'), rows[:rows.rfind('hot_')]):
                with self.assertRaises(AssertionError):
                    collect(io.StringIO(header+broken), 'range')

    def test_inertia_pairs(self):
        header = 'case,variant,mOhm,lag_s,t,soc_end,acceptance_A,external_hint\n'
        rows = ''.join(f'hot_low{bias}_inertia{seed},{v},{r},{lag},0,15,12,0\n'
                       for bias in (2, 3, 4) for seed in (0, 353, 8287)
                       for r in (22, 28, 34, 40, 46) for lag in (13, 37, 54, 61, 69) for v in (10, 11))
        with patch('thermal_long.analyze', return_value={'wall': 43}):
            self.assertEqual(len(collect(io.StringIO(header+rows), 'inertia')), 225)
            for broken in (rows.replace(',22,', ',20,'), rows.replace(',69,', ',65,'), rows+rows):
                with self.assertRaises(AssertionError):
                    collect(io.StringIO(header+broken), 'inertia')


if __name__ == '__main__':
    unittest.main()
