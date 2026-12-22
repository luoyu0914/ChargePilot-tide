"""Turn thermal_loop.c CSV on stdin into a self-contained HTML report."""
import csv
import json
import sys
from collections import defaultdict
from pathlib import Path
from statistics import mean


def collect(stream):
    runs = defaultdict(list)
    for row in csv.DictReader(stream):
        key = (row['case'], int(row['mOhm']), int(row['lag_s']), int(row['variant']))
        t = int(row['t'])
        assert t == len(runs[key])
        stop = int(row['stop'])
        amps = float(row['current_A'])
        assert not stop or (amps == 0 and int(row['target_mA']) == 0)
        assert int(row['target_mA']) <= int(row['engine_mA'])
        assert float(row['sensor_C']) < 47 or stop
        ready = int(row['ready'])
        assert not ready or (key[-1] == 2 and t >= 40 and not stop)
        observed = [float(row[col]) if ready else None for col in ('net_W', 'equilibrium_A')]
        runs[key].append((float(row['cell_C']), amps, float(row['wall_C']), stop,
                          int(row['target_mA']), *observed))
    assert len(runs) == 162 and all(len(r) == 1200 for r in runs.values())
    return runs


def summarize(rows):
    cell, amps, wall, stop, target, *_ = zip(*rows)
    assert min(wall) == max(wall)
    return [round(max(cell), 3), sum(t > wall[0] for t in cell), round(mean(amps), 3),
            sum(stop), round(sum(abs(a-b) for a, b in zip(amps, amps[1:])), 2),
            sum(a != b for a, b in zip(target, target[1:]))]


def report(runs):
    records = {}
    for name in ('idle', 'game', 'hot', 'stress', 'cooler', 'burst'):
        for r in (20, 30, 40):
            for lag in (4, 8, 12):
                group = [runs[name, r, lag, v] for v in (0, 1, 2)]
                assert group[0][0] == group[1][0] == group[2][0]
                assert all(bool(sum(x[3] for x in rows)) == (name == 'stress') for rows in group)
                records[f'{name}-{r}-{lag}'] = {
                    'observer': [row[5:] for row in group[2]],
                    'wall': group[0][0][2], 'stats': [summarize(rows) for rows in group],
                    'lines': [[[round(x[i], 3) for x in rows] for rows in group] for i in (0, 1)]}
        sub = [v['stats'] for k, v in records.items() if k.startswith(name+'-')]
        print(name, 'reference', records[name+'-30-8']['stats'], 'lower counts',
              [sum(b[i] < a[i] for a, _, b in sub) for i in range(6)], file=sys.stderr)
    template = Path(__file__).with_name('thermal_report.html').read_text(encoding='utf-8')
    print(template.replace('/*TRACES*/null', json.dumps(records, separators=(',', ':'))))


if __name__ == '__main__':
    report(collect(sys.stdin))
