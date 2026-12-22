"""Offline CPU/battery timing comparison on an explicitly supplied history CSV."""
import argparse
import csv
import json
import re
import sys
from collections import defaultdict
from statistics import median


HEADER = ('ts,temp_c,pred_c,wall_c,current_ma,target_ma,soc,state,src,power_mw,voltage_mv,'
          'pred_signal,thermal_step_ma,control,screen,scene,shadow_state,shadow_ma,net_w,'
          'lead_c,external_hint,cpu_temp_c').split(',')


def number(value, maximum, tenths=False):
    if not re.fullmatch(r'[0-9]{1,12}(?:\.[0-9])?' if tenths else r'[0-9]{1,12}', value):
        raise ValueError
    n = round(float(value)*10) if tenths else int(value)
    if n > maximum:
        raise ValueError
    return n


def parse(fields):
    if len(fields) != len(HEADER):
        raise ValueError
    row = dict(zip(HEADER, fields))
    src, scene, control = row['src'], row['scene'], row['control']
    if (src not in ('wired', 'wireless') or scene not in ('idle', 'screen', 'game')
            or control not in ('active', 'observe') or row['shadow_state'] != 'ready'
            or row['external_hint'] not in ('0', '1') or row['state'] not in ('thermal', 'game_cap')
            or (row['state'] == 'game_cap' and scene != 'game')
            or row['screen'] != ('idle' if scene == 'idle' else 'interactive')):
        raise ValueError
    t = number(row['ts'], 253402300799)
    number(row['soc'], 99)
    wall = number(row['wall_c'], 520, True)
    ma = number(row['current_ma'], 25000)
    cell = number(row['temp_c'], 550, True)
    cpu = number(row['cpu_temp_c'], 1300, True)
    if wall < 300 or ma == 0 or cpu < 50:
        raise ValueError
    return t, (src, scene, control, wall), (cpu, cell, ma, int(row['external_hint']))


def compare(stream):
    reader = csv.reader(stream, strict=True)
    if next(reader, None) != HEADER:
        raise ValueError('expected a 22-column ChargePilot history with cpu_temp_c')
    buckets = defaultdict(lambda: defaultdict(list))
    rows = skipped = breaks = windows = unstable = 0
    window = []
    last = None
    for fields in reader:
        rows += 1
        try:
            t, group, sample = parse(fields)
        except ValueError:
            skipped += 1
            last = None
            window.clear()
            continue
        if last and (last[0]+1 != t or last[1] != group or abs(last[2]-sample[1]) > 10):
            breaks += 1
            window.clear()
        last = t, group, sample[1]
        window.append(sample)
        if len(window) < 61:
            continue
        windows += 1
        cpu, cell, ma, hints = zip(*window)
        window.clear()
        if max(ma)-min(ma) > 200:
            unstable += 1
            continue
        # Use disjoint 5-s medians. No battery samples used for the response
        # precede or overlap the CPU change. This does not establish causality.
        change = median(cpu[16:21])-median(cpu[:5])
        rise = median(cell[56:])-median(cell[21:26])
        kind = 'rising' if change >= 30 else 'flat' if abs(change) <= 10 else 'other'
        key = (*group, median(cell[:5])//20*2, sum(ma)//(61*500)*500)
        buckets[key][kind].append((rise, any(hints[21:])))
    groups = []
    for (src, scene, control, wall, band, current), data in sorted(buckets.items()):
        def summary(kind):
            values = data[kind]
            return dict(windows=len(values), hint_windows=sum(hint for _, hint in values),
                        median_battery_change_C=median(v for v, _ in values)/10 if values else None)
        rising, flat = summary('rising'), summary('flat')
        delta = None
        if min(rising['windows'], flat['windows']) >= 3:
            delta = round(rising['median_battery_change_C']-flat['median_battery_change_C'], 3)
        groups.append(dict(src=src, scene=scene, control=control, wall_C=wall/10, temp_from_C=band,
                           current_from_mA=current, rising=rising, flat=flat,
                           other_windows=len(data['other']), difference_C=delta))
    return dict(schema=1, advisory_only=True, rows=rows, skipped=skipped, breaks=breaks,
                windows=windows, unstable_current=unstable, groups=groups)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.parse_args()
    try:
        result = compare(sys.stdin)
    except (csv.Error, ValueError):
        parser.error('expected valid 22-column ChargePilot CSV with cpu_temp_c')
    print(json.dumps(result, indent=2))
