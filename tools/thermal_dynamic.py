"""Validate simulated poll intervals, then generate paired CSV and offline charts."""
import argparse
import csv
import json
import sys
from itertools import groupby, product
from pathlib import Path

HEADER = ('profile,cell_J_K,mOhm,lag_s,clock,mode,t_ms,dt_ms,load_W,cell_C,peak_C,sensor_C,'
          'wall_C,engine_mA,target_mA,current_A,soc_end,state,advice_mA,over_ms,stop').split(',')
PROFILES = ('steady', 'pulse', 'ramp', 'game', 'stress')
CLOCKS = ('regular', 'jitter', 'drift', 'stall', 'failure', 'mixed')
OUTAGES = ((70, 75), (320, 335), (1840, 1870), (4050, 4053), (6200, 6210))
END = 7200000


def analyze(key, rows):
    scene, _, _, _, clock, mode = key
    game = scene in ('game', 'stress')
    wall = 40 if game else 43
    now = over = stopped = ready = missed = valid = edits = 0
    detail_until = 180000
    peak, soc = 0., 15.
    previous = pending = previous_peak = None
    prior_dt = 0
    points, gaps, schedule = [], [], []
    warming = 0
    for row in rows:
        t, dt = map(int, row[6:8])
        load, cell, top = map(float, row[8:11])
        sensor = float(row[11]) if row[11] else None
        engine, target = map(int, row[13:15])
        amps, end = map(float, row[15:17])
        state, advice = row[17:19]
        hot, stop = map(int, row[19:])
        assert t == now and 0 < dt <= 1200 and not dt%100 and t+dt <= END
        assert int(row[12]) == wall and 0 < load <= 5 and 0 <= cell <= top <= 90
        assert previous_peak is None or previous_peak >= cell
        assert 0 <= hot <= dt and not hot%100 and (not hot or top >= wall)
        assert 0 <= amps <= 12 and soc <= end <= min(100, soc+12*dt/216000+1e-6)
        assert 1000 <= engine <= (2000 if game else 12000) and stop in (0, 1)
        assert (target == 0 if stop else 1000 <= target <= engine)
        assert not stop or end == soc
        if previous:
            assert previous[2] == 0 or amps == 0
            edits += previous[1] != target
        control = (engine, target, stop)
        absent = state in ('failed', 'skipped')
        assert (sensor is None) == absent and bool(advice) == (state == 'ready')
        if absent:
            assert previous == control
            missed += dt
            warming = 0
            detail_until = max(detail_until, t+dt+60000)
            if not gaps or gaps[-1][1] != t:
                gaps.append([t, t+dt, state, None])
                pending = gaps[-1]
            else:
                assert gaps[-1][2] == state
                gaps[-1][1] += dt
        else:
            assert 0 <= sensor < 47 or (47 <= sensor <= 85 and stop)
            valid += 1
            if state == 'ready':
                assert warming == 40 and not stop and 1000 <= int(advice) <= engine
                ready += dt
                if pending is not None:
                    pending[3] = t-pending[1]
                    pending = None
            else:
                assert state in ('paused', 'warming')
                warming = warming+1 if state == 'warming' else 0
                assert warming <= 40
            expected = int(advice) if mode == 'tide' and advice else engine
            assert target == (0 if stop else expected)
        # Keep dense points through rewarming as well as all state edges.
        if (t <= detail_until or now+dt == END or t//10000 != (t-prior_dt)//10000 or
                points[-1][-1] != state or previous != control or abs(points[-1][4]-load) >= 0.5):
            points.append([t/1000, round(cell, 3), sensor, round(amps, 3), load, target, state])
        schedule.append((dt, load, state if absent else None))
        prior_dt = dt
        now += dt
        over += hot
        stopped += stop*dt
        previous, previous_peak, peak, soc = control, top, max(peak, top), end
    assert now == END
    assert len(gaps) == (0 if clock in ('regular', 'jitter', 'drift') else len(OUTAGES))
    stats = dict(peak_C=peak, over_s=over/1000, end_pct=soc, stop_s=stopped/1000,
                 edits=edits, samples=valid, ready_s=ready/1000, missing_s=missed/1000,
                 recovered=sum(g[3] is not None for g in gaps))
    return dict(stats=stats, gaps=gaps, points=points), schedule


def collect(stream, smoke=False):
    reader = csv.reader(stream)
    assert next(reader) == HEADER
    grid = product(PROFILES, ('85', '110', '140'), ('24', '42'), ('12', '48'))
    if smoke:
        grid = product(('pulse', 'stress'), ('110',), ('42',), ('48',))
    groups = groupby(reader, key=lambda row: tuple(row[:6]))
    records = {}
    initial = {}
    for case in grid:
        regular = drift = None
        for clock in CLOCKS:
            pair = []
            for mode in ('engine', 'tide'):
                key, rows = next(groups, (None, None))
                assert key == (*case, clock, mode), key
                run, schedule = analyze(key, rows)
                if not pair:
                    reference = schedule
                else:
                    assert reference == schedule
                pair.append(run)
            times = [(dt, load) for dt, load, _ in schedule]
            if clock == 'regular':
                regular = times
                assert all(dt == 1000 for dt, _ in times)
                initial[case] = pair[0]['points'][40][1]
            elif clock == 'jitter':
                assert len(times) == len(regular) and {dt for dt, _ in times} == {900, 1000, 1100}
            elif clock == 'drift':
                drift = times
                assert {dt for dt, _ in times[:-1]} == {900, 1000, 1100, 1200}
            else:
                assert times == (drift if clock == 'mixed' else regular)
                for i, (start, end) in enumerate(OUTAGES):
                    action = 'failed' if clock == 'failure' or (clock == 'mixed' and i%2) else 'skipped'
                    a, b, kind, _ = pair[0]['gaps'][i]
                    assert kind == action and 0 <= a-start*1000 < 1200 and 0 <= b-end*1000 < 1200
            records['-'.join((*case, clock))] = pair
    assert next(groups, None) is None
    if not smoke:
        # Under the same initial load, less thermal mass heats faster. Check
        # this before any tide advice and before the pulse or ramp starts.
        for r, lag in product(('24', '42'), ('12', '48')):
            low, mid, high = (initial['steady', c, r, lag] for c in ('85', '110', '140'))
            assert low > mid > high
            for c in ('85', '110', '140'):
                assert initial['steady', c, r, lag] == initial['pulse', c, r, lag] == initial['ramp', c, r, lag]
    return records


def write_summary(out, records):
    writer = csv.writer(out)
    writer.writerow([*HEADER[:6], *next(iter(records.values()))[0]['stats'],
                     *(f'ready_after_{start}s_ms' for start, _ in OUTAGES)])
    for key, pair in records.items():
        for mode, run in zip(('engine', 'tide'), pair):
            lags = [gap[3] for gap in run['gaps']]
            lags.extend([None]*(len(OUTAGES)-len(lags)))
            writer.writerow([*key.split('-'), mode, *run['stats'].values(), *lags])


def render(records):
    html = Path(__file__).with_suffix('.html').read_text(encoding='utf-8')
    return html.replace('/*RUNS*/null', json.dumps(records, separators=(',', ':'), allow_nan=False))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--summary', type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error('do not disable trace assertions with -O')
    results = collect(sys.stdin)
    if args.summary:
        with args.summary.open('w', newline='', encoding='utf-8-sig') as output:
            write_summary(output, results)
    print(render(results))
