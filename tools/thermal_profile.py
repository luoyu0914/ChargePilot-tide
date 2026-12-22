"""Aggregate one device's local CSV from stdin. Never emit raw session identifiers."""
import argparse
import csv
import json
import sys
from collections import defaultdict, deque
from statistics import mean, median


def profile(stream, *, ready_only=False, bounds=None):
    reader = csv.DictReader(stream)
    if not {'ts', 'temp_c', 'current_ma', 'soc', 'src', 'state'} <= set(reader.fieldnames or []):
        raise ValueError('expected ChargePilot history CSV')
    if ready_only and not {'shadow_state', 'scene', 'control', 'external_hint'} <= set(reader.fieldnames):
        raise ValueError('expected history with advice columns')
    bins = defaultdict(list)
    inertia = defaultdict(list)
    window = []
    recent = deque(maxlen=5)
    pending = None
    stable = None
    sustained = defaultdict(int)
    missing = gaps = samples = 0
    previous_control = None
    for row in reader:
        try:
            t, temp, ma = int(row['ts']), float(row['temp_c']), int(row['current_ma'])
            if bounds is not None and 0 <= t <= 253402300799:
                bounds['start'] = min(t, bounds.get('start', t))
                bounds['end'] = max(t, bounds.get('end', t))
            if ready_only and (row['shadow_state'] != 'ready' or row['external_hint'] != '0'
                               or row['control'] not in ('active', 'observe')
                               or row['scene'] not in ('idle', 'screen', 'game')
                               or row['state'] not in ('thermal', 'game_cap')
                               or (row['state'] == 'game_cap' and row['scene'] != 'game')
                               or not (0 <= t <= 253402300799 and 0 <= temp <= 55 and ma <= 25000)):
                raise ValueError
            if not (-20 <= temp <= 65 and 0 < ma <= 30000 and 0 <= int(row['soc']) < 100
                    and row['src'] in ('wired', 'wireless') and row['state'] in
                    ('thermal', 'game_cap', 'cc', 'cc_thermal_clamp', 'night_cap')):
                raise ValueError
        except (ValueError, TypeError):
            pending = stable = None
            recent.clear()
            window.clear()
            missing += 1
            continue
        scene = row.get('scene') or ('game_cap' if row['state'] == 'game_cap' else 'unknown')
        if scene not in ('idle', 'screen', 'game', 'game_cap'):
            scene = 'unknown'
        group = (row['src'], scene)
        if recent and (t != recent[-1][0]+1 or group != recent[-1][2]
                       or (ready_only and previous_control != row['control'])):
            pending = stable = None
            recent.clear()
            window.clear()
            gaps += 1
        previous_control = row.get('control')
        # Align post-drop windows to the event rather than the minute boundary.
        if pending:
            base, peak, when, begin, old = pending
            if ma > old-400:
                pending = None
            else:
                if temp > peak:
                    peak, when = temp, t-begin
                pending = base, peak, when, begin, old
                if t-begin == 40:
                    inertia[group].append((peak-base, when))
                    pending = None
        if not pending and len(recent) == 5:
            old = min(p[1] for p in recent)
            if ma <= old-500:
                pending = temp, temp, 0, t, old
        recent.append((t, ma, group))
        window.append((temp, ma))
        if len(window) != 61:
            continue
        start = window[0][0]
        current = [p[1] for p in window]
        # Only compare sustained states, not transient current steps.
        same_band = not ready_only or all(p[0]//2 == start//2 for p in window)
        if same_band and max(current)-min(current) <= 200:
            key = (*group, int(start//2)*2, int(mean(current)//500)*500)
            bins[key].append(temp-start)
            if abs(round(temp-start, 3)) <= .1:
                count = stable[1]+1 if stable and stable[0] == key else 1
                stable = key, count
                if count == 5:
                    sustained[key] += 1
                    stable = None
            else:
                stable = None
        else:
            stable = None
        samples += 1
        window.clear()
    stats = []
    for (src, scene, temp, ma), values in sorted(bins.items()):
        stats.append(dict(src=src, scene=scene, temp_from_C=temp, current_from_mA=ma,
                          stable_5min_blocks=sustained[src, scene, temp, ma],
                          windows=len(values), median_C_per_min=round(median(values), 3),
                          stable_windows=sum(abs(round(v, 3)) <= .1 for v in values)))
    return dict(schema=1, advisory_only=True, skipped_rows=missing, breaks=gaps, windows=samples,
                bins=stats, after_drop=[dict(src=k[0], scene=k[1], windows=len(v),
                median_rise_C=round(median(x for x, _ in v), 3), median_peak_delay_s=median(y for _, y in v))
                for k, v in sorted(inertia.items())])


def evaluate(earlier, later):
    """Compare stable historical groups with a separate session, never fit on the latter."""
    train, test = {}, {}
    reference = profile(earlier, ready_only=True, bounds=train)
    held_out = profile(later, ready_only=True, bounds=test)
    if not train or not test or train['end'] >= test['start']:
        raise ValueError('expected two non-overlapping sessions in chronological order')

    def key(b):
        return b['src'], b['scene'], b['temp_from_C'], b['current_from_mA']

    known = {key(b): b for b in reference['bins']
             if b['stable_5min_blocks'] and b['stable_windows'] >= 0.8*b['windows']}
    matches = []
    for b in held_out['bins']:
        ref = known.get(key(b))
        if ref:
            matches.append(dict(**b, reference_windows=ref['windows'],
                                reference_median_C_per_min=ref['median_C_per_min'],
                                delta_C_per_min=round(b['median_C_per_min']-ref['median_C_per_min'], 3)))
    return dict(schema=1, advisory_only=True, reference_groups=len(known),
                reference_skipped=reference['skipped_rows'], held_out_skipped=held_out['skipped_rows'],
                held_out_windows=held_out['windows'], matched_windows=sum(b['windows'] for b in matches),
                matches=matches)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--reference', help='earlier CSV from the same device; stdin must be a separate session')
    args = parser.parse_args()
    if args.reference:
        with open(args.reference, encoding='utf-8', newline='') as source:
            try:
                result = evaluate(source, sys.stdin)
            except ValueError as exc:
                parser.error(str(exc))
    else:
        result = profile(sys.stdin)
    print(json.dumps(result, indent=2))
