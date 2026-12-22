"""Check thermal_loop traces and summarize long runs and sensor validation suites."""
import argparse
import csv
import json
import sys
from itertools import groupby
from pathlib import Path
from statistics import mean

VERSIONS = ('原策略', '预调', '自适应', '惯性', 'RC.2', 'RC.3', 'RC.4', 'RC.5', 'RC.6', 'RC.7', 'RC.8', 'RC.9')
SENSORS = ('nominal', 'low', 'high', 'noise1', 'noise2', 'noise3', 'noise4', 'mixed1', 'mixed2')
HOLDOUT = tuple(f'low{b}_seed{s}' for b in (1, 2) for s in (521, 2027, 9953))

VALIDATION = tuple(f'{name}_low{b}_test{seed}' for name, b in
                   (('hot', 2), ('hot', 3), ('game', 1), ('burst', 1)) for seed in (313, 4099, 65537))
LAG_CHECK = tuple(f'hot_low{b}_lag{seed}' for b in (2, 3) for seed in (0, 929, 7919, 104729))
BIAS_CHECK = tuple(f'hot_low{b}_bias{seed}' for b in (2, 3, 4) for seed in (0, 239, 1877))
RANGE_CHECK = tuple(f'hot_low{b}_range{seed}' for b in (2, 3, 4) for seed in (0, 881, 9973))
INERTIA_CHECK = tuple(f'hot_low{b}_inertia{seed}' for b in (2, 3, 4) for seed in (0, 353, 8287))
# Probe labels, lag times and first policy index, matching thermal_loop.c.
SUITES = {
    'main': (('idle','screen','game','hot','stress','cooler','burst'), (4,8,12), 0),
    'sensors': (SENSORS, range(4,25,4), 4),
    'holdout': (HOLDOUT, range(6,31,8), 5),
    'validation': (VALIDATION, range(5,33,9), 6),
    'lag': (LAG_CHECK, range(9,46,9), 7),
    'bias': (BIAS_CHECK, range(7,53,9), 8),
    'range': (RANGE_CHECK, (11,29,47,56,65), 9),
    'inertia': (INERTIA_CHECK, (13,37,54,61,69), 10),
}


def score(peak, wall, over, stops, end, avg_soc, extra):
    """Fixed simulation rubric, not a safety estimate or a controller input."""
    if stops or peak >= 47:
        return None
    thermal = 25 * (1 - min(1, max(0, peak-wall)/2)) + 25 * (1-over/7200)
    speed = 15 * ((end-15) + (avg_soc-15)) / 85
    smooth = 20 * (1 - min(1, extra/20))
    return round(thermal + speed + smooth, 2)


def analyze(rows, variant):
    soc, peak, prev = 15., -100., None
    over = stops = edits = variation = hint = full = integral = max_amps = 0
    chart = []
    for i, row in enumerate(rows):
        assert i == int(row[4])
        cell, sensor, wall, engine, target, amps, stop = map(float, (row[j] for j in (5,7,8,9,10,11,12)))
        end, limit, external = map(float, row[18:])
        assert 0 <= target <= engine and 0 <= amps <= limit + .00011
        assert abs(limit - (0 if soc == 100 else min(12, .3+11.7*(100-soc)/25))) < .0001
        assert soc <= end <= 100 and abs(end-soc-amps/216) < .000002
        assert not stop or not (target or amps)
        assert sensor < 47 or stop
        assert not external or (3 <= variant < len(VERSIONS) and int(row[17]) and not stop)
        assert soc < 100 or amps == 0
        if not i:
            first_amps, initial_wall = amps, wall
        assert wall == initial_wall
        max_amps = max(max_amps, amps)
        integral += end
        if prev is not None:
            variation += abs(amps-prev)
            edits += target != last
        prev, last, soc = amps, target, end
        if end == 100 and not full:
            full = i+1
        peak = max(cell, peak)
        over += cell > wall
        stops += int(stop)
        hint += int(external)
        if i % 10 == 0 or i == 7199:
            chart.append([round(cell, 3), round(amps, 3), round(end, 2), int(external)])
    assert i == 7199
    # Subtract the minimum travel through the observed peak. The initial
    # ramp and the single final taper aren't oscillations.
    extra = max(0, variation - (2*max_amps - first_amps - amps))
    avg = integral/7200
    points = score(peak, wall, over, stops, soc, avg, extra)
    return dict(stats=[peak, over, soc, full, stops, edits, round(variation, 2), hint,
                       round(extra, 3), round(avg, 4), points],
                wall=wall, chart=chart)


def collect(stream, suite='main'):
    probes, lags, start = SUITES[suite]
    reader = csv.reader(stream)
    assert next(reader)[-3:] == ['soc_end', 'acceptance_A', 'external_hint']
    records = {}
    for key, rows in groupby(reader, key=lambda row: tuple(row[:4])):
        name, v, resistance, lag = key
        group = records.setdefault(f'{name}-{resistance}-{lag}', [])
        assert int(v) == start + len(group)
        run = analyze(rows, int(v))
        if suite != 'main':
            wall = 40 if name.startswith(('game_', 'burst_')) else 43
            assert run['wall'] == wall
        group.append(run)
    resistances = {'range': range(20, 46, 5), 'inertia': range(22, 47, 6)}.get(suite, (20, 30, 40))
    assert set(records) == {f'{name}-{r}-{lag}' for name in probes
                            for r in resistances for lag in lags}
    for key, group in records.items():
        assert len(group) == len(VERSIONS)-start and len({run['wall'] for run in group}) == 1
        if suite == 'main':
            assert all(bool(run['stats'][4]) == key.startswith('stress-') for run in group)
    return records


def write_summary(summary, records, suite='main'):
    versions = VERSIONS[SUITES[suite][2]:]
    with summary.open('w', encoding='utf-8-sig', newline='') as out:
        writer = csv.writer(out)
        label = '高温传感器条件' if suite in ('sensors', 'holdout') else '场景'
        writer.writerow((label+',内阻_mΩ,滞后_s,策略,峰温_°C,超墙_s,末电量_%,满电用时_s,停充_s,目标变更次数,电流总变动_A,外部加热提示_s,额外变动_A,平均电量_%,综合分').split(','))
        for key, group in records.items():
            assert len(group) == len(versions)
            for version, run in zip(versions, group):
                stats = run['stats'].copy()
                if not stats[3]:
                    stats[3] = None  # Not full within two hours, not a zero-second charge.
                writer.writerow([*key.split('-'), version, *stats])


def game_summary(stream, records):
    """Check matched baselines before reporting the separate CPU proxy experiment."""
    reader = csv.reader(stream)
    assert next(reader) == 'case,mOhm,lag_s,proxy,hold_s,trigger_s,limited_s,peak_C,over_s,soc_end,edits,stops_s'.split(',')
    rows = {}
    for scene, r, lag, proxy, hold, trigger, cuts, peak, over, end, edits, stops in reader:
        key = f'{scene}-{r}-{lag}'
        base = records[key][-1]['stats']
        tag = (key, proxy, int(hold))
        assert tag not in rows and 0 <= int(cuts) <= int(hold)
        stats = [float(peak), int(over), float(end), int(edits), int(stops)]
        if not int(cuts):
            assert stats == [base[i] for i in (0, 1, 2, 5, 4)]
        assert int(trigger) >= 0 or not int(cuts)
        rows[tag] = stats
    result = []
    for scene in ('burst', 'game', 'stress'):
        keys = [key for key in records if key.startswith(scene+'-')]
        assert len(keys) == 9
        for proxy in ('flat', 'track', 'delayed', 'missing', 'false_rise'):
            if scene == 'burst' and proxy == 'false_rise':
                continue
            for hold in (0, 60, 120):
                group = [rows.pop((k, proxy, hold)) for k in keys]
                if proxy in ('flat', 'missing') or (scene != 'burst' and proxy != 'false_rise'):
                    continue
                result.append([scene, proxy, hold, *map(mean, zip(*group)),
                               sum(a[0] > records[k][-1]['stats'][0] for k, a in zip(keys, group))])
    assert not rows
    return result


def report(stream, summary=None, sensor_stream=None, holdout_stream=None, validation_stream=None,
           lag_stream=None, bias_stream=None, game_stream=None, range_stream=None, inertia_stream=None):
    records = collect(stream)
    if summary:
        write_summary(summary, records)
    checks = {}
    for suite, path in [('sensors', sensor_stream), ('holdout', holdout_stream),
                        ('validation', validation_stream), ('lag', lag_stream), ('bias', bias_stream),
                        ('range', range_stream), ('inertia', inertia_stream)]:
        if path is None:
            continue
        with path.open(encoding='utf-8') as src:
            extra = collect(src, suite)
        if suite == 'sensors':
            for key, group in records.items():
                if key.startswith('hot-'):
                    assert extra['nominal'+key[3:]] == group[4:]
        if summary:
            write_summary(summary.with_name(f'{summary.stem}-{suite}.csv'), extra, suite)
        checks.update(extra)
    for ref in (0, len(VERSIONS)-2):
        for i, metric in [(0, 'peak_C'), (1, 'over_s'), (2, 'soc_end'), (5, 'edits'),
                          (6, 'variation_A'), (8, 'extra_A'), (10, 'score')]:
            delta = [g[-1]['stats'][i] - g[ref]['stats'][i] for g in records.values()
                     if g[-1]['stats'][i] is not None and g[ref]['stats'][i] is not None]
            if not delta:
                continue
            print(VERSIONS[-1], 'vs', VERSIONS[ref], metric, 'lower/equal/higher (0.01)',
                  sum(d <= -.005 for d in delta), sum(abs(d) < .005 for d in delta),
                  sum(d >= .005 for d in delta), 'mean delta', round(mean(delta), 4), file=sys.stderr)
    template = Path(__file__).with_suffix('.html').read_text(encoding='utf-8')
    games = None
    if game_stream:
        with game_stream.open(encoding='utf-8') as src:
            games = game_summary(src, records)
    def encode(data):
        return json.dumps(data, separators=(',', ':'), allow_nan=False)
    print(template.replace('/*GAME*/null', encode(games)).replace('/*DATA*/null', encode(records))
          .replace('/*SENSORS*/null', encode(checks or None)))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--summary', type=Path, help='also write per-run statistics as CSV')
    parser.add_argument('--sensors', type=Path, help='also compare hot --sensor-check traces')
    parser.add_argument('--holdout', type=Path, help='also compare --sensor-holdout traces')
    parser.add_argument('--validation', type=Path, help='also compare RC.5 --validation traces')
    parser.add_argument('--lag-check', type=Path, help='also compare RC.6 lag and bias pairs')
    parser.add_argument('--bias-check', type=Path, help='also compare RC.7 bias and stress pairs')
    parser.add_argument('--game-lead', type=Path, help='include separate game CPU proxy trials')
    parser.add_argument('--range-check', type=Path, help='also compare RC.8 extended resistance and lag pairs')
    parser.add_argument('--inertia-check', type=Path, help='compare RC.8 and RC.9 with a different cell heat capacity')
    args = parser.parse_args()
    report(sys.stdin, args.summary, args.sensors, args.holdout, args.validation, args.lag_check,
           args.bias_check, args.game_lead, args.range_check, args.inertia_check)
