"""Fail-closed offline checks, not authorization to use hardware."""
import argparse
import csv
import sys
from itertools import product
from statistics import mean

import thermal_glide
from thermal_inertia import FIELDS

SCENES = {'wired_idle': '有线息屏', 'wired_screen': '有线亮屏', 'wired_game': '有线游戏',
          'wireless_idle': '无线息屏', 'wireless_screen': '无线亮屏', 'wireless_game': '无线游戏'}
METHODS = {'engine': '原引擎', 'rc9': '执行旧建议（假设）', 'brake': 'RC.18',
           'trend': '长趋势', 'conservative': '长趋势＋保守恢复'}
CANDIDATES = ('trend', 'conservative')
RESERVE = {'engine': METHODS['engine'], 'brake': METHODS['brake'], 'reserve': '积热保护'}
GAPS = dict(thermal_glide.GAPS, q_fail=6, q_stall=6)


def channels():
    return product(SCENES, ('96', '126'), ('34', '48'), ('35', '75'), ('q_fail', 'q_stall'), ('clean', 'q_noise'))


def grid():
    yield from thermal_glide.grid()
    yield from channels()


def collect(stream, scenarios=grid, methods=METHODS):
    reader = csv.reader(stream)
    if next(reader, None) != FIELDS + ['sensor']:
        raise ValueError('invalid qualification header')
    runs = {}
    for key in scenarios():
        if key in runs:
            raise ValueError(f'duplicate case: {key}')
        group = runs[key] = {}
        wall = 40 if key[0] in ('game', 'stress') or key[0].endswith(('_game', '_screen')) else 43
        for method in methods:
            row = next(reader, [])
            if len(row) != len(FIELDS)+1 or (*row[:5], row[-1]) != key or row[5] != method:
                raise ValueError(f'expected {key} {method}')
            peak, over, soc, stop = map(float, row[6:10])
            edits, resumes, ups, cuts, guarded, vetoes, raises = map(int, row[10:17])
            if not (0 < peak < 90 and 0 <= over <= 7200 and 15 <= soc <= 100 and 0 <= stop <= 7200
                    and (not over or peak >= wall) and resumes == GAPS[key[4]] and 0 <= ups <= resumes
                    and 0 <= guarded <= resumes and 0 <= cuts <= edits and 0 <= raises <= edits and vetoes >= 0):
                raise ValueError(f'invalid metrics: {key} {method}')
            group[method] = dict(zip(FIELDS[6:], (peak, over, soc, stop, edits, resumes, ups,
                                                 cuts, guarded, vetoes, raises)))
    if next(reader, None) is not None:
        raise ValueError('extra qualification data')
    return runs


def comparisons(runs):
    idle = {k: g for k, g in runs.items() if k[0] not in SCENES and k[0] not in ('game', 'stress')}
    yield '历史息屏', idle, 'brake'
    yield '历史息屏', idle, 'engine'
    yield '历史游戏及压力', {k: g for k, g in runs.items() if k[0] in ('game', 'stress')}, 'engine'
    for key, label in SCENES.items():
        yield label, {k: g for k, g in runs.items() if k[0] == key}, 'engine'


def assess(rows, base, candidate):
    pairs = [(g[base], g[candidate]) for g in rows.values()]
    if not pairs:
        raise ValueError('empty comparison')
    added = sum(a['over_s'] == 0 < b['over_s'] for a, b in pairs)
    hotter = sum(b['peak_C'] > a['peak_C'] for a, b in pairs)
    ups = sum(b['up_on_resume'] for _, b in pairs)
    delta = sum(round(10*b['over_s'])-round(10*a['over_s']) for a, b in pairs)
    passed = not (added or hotter or ups or delta > 0)
    return passed, added, hotter, ups, delta/10, mean(b['end_pct']-a['end_pct'] for a, b in pairs)


def render(runs, methods=METHODS):
    candidates = ('reserve',) if 'reserve' in methods else CANDIDATES
    groups = list(comparisons(runs))
    qualified = [m for m in candidates if all(assess(rows, base, m)[0] for _, rows, base in groups)]
    print('''<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>潮汐 · 实控准入检查</title>
<style>body{max-width:960px;margin:auto;padding:16px;font:16px/1.6 system-ui;color:#123348}
section{padding:12px;background:#fff3e4;border-left:4px solid #a9430b}div{overflow:auto}h1{font-size:1.5em}
table{width:100%;border-collapse:collapse;font-size:14px;white-space:nowrap}td,th{padding:8px;text-align:right;
border-bottom:1px solid #ccdedf}th,td:first-child{background:#edf7f6}td:first-child{text-align:left}
summary{color:#086965;cursor:pointer;padding:10px 0}</style></head><body><h1>潮汐 · 实控准入检查</h1>''')
    print('<section>通过离线指标：' + ('、'.join(methods[m] for m in qualified) or '无') +
          '。仅模拟，不代表硬件验证或写入授权。</section>')
    print(f'<p>{len(runs):,} 组 × {len(methods)} 种策略，每条两小时。历史息屏同时对照 RC.18 和原引擎，不能将两行相加。'
          '其他场景对照原引擎。时间差为候选减基准，负数表示缩短。例数指工况，不是手机数量。</p>')
    idle = groups[0][1]
    if idle:
        _, added, hotter, ups, delta, _ = assess(idle, 'engine', 'brake')
        print(f'<p>历史息屏单独复核：RC.18 对原引擎新增超墙 {added} 组、峰温升高 {hotter} 组，'
              f'恢复首点升流 {ups} 次，累计超墙时长差 {delta:+,.1f} 秒。</p>')
    for case in ('train,110,42,48,burst,normal', 'pulse,105,44,33,shift_stall,wander_noise'):
        row = runs.get(tuple(case.split(',')))
        if row:
            print(f'<p><strong>{case}</strong> · 超墙秒数 / 峰温<br>' + '；'.join(
                f'{label} {row[m]["over_s"]:.1f} s / {row[m]["peak_C"]:.5f}°C'
                for m, label in methods.items()) + '</p>')
    for m in candidates:
        over = sum(g[m]['over_s'] > 0 for g in runs.values())
        print(f'<p>{methods[m]}：{over} 组仍有超墙。相对通过不代表绝对不超墙。末电量差为组内平均值。</p>')
        stopped = sum(g[m]['stop_s'] > 0 for g in runs.values())
        worst = max(runs, key=lambda key: runs[key][m]['peak_C'])
        print(f'<p>峰温最高的工况：{", ".join(worst)}，达到 {runs[worst][m]["peak_C"]:.3f}°C。'
              f'共 {stopped} 组触发原引擎停充。停充后外部热负载仍按模型持续，限流不能消除外部热源。</p>')
        print(f'<h2>{methods[m]}</h2><div><table><tr><th>工况 / 对照</th><th>组数</th><th>仍超墙</th><th>新增超墙</th>'
              '<th>峰温升高</th><th>恢复首点升流</th><th>超墙秒差</th><th>末电量差（百分点）</th><th>结果</th></tr>')
        for title, group, base in groups:
            passed, added, hotter, ups, delta, soc = assess(group, base, m)
            crossings = sum(g[m]['over_s'] > 0 for g in group.values())
            print(f'<tr><td>{title} / {methods[base]}</td><td>{len(group)}</td><td>{crossings}</td>'
                  f'<td>{added}</td><td>{hotter}</td>'
                  f'<td>{ups}</td><td>{delta:+,.1f}</td><td>{soc:+.3f}</td><td>{"通过" if passed else "拦截"}</td></tr>')
        print('</table></div>')
        for title, group, base in groups:
            worse = [(g[m]['over_s']-g[base]['over_s'], k, g[base], g[m]) for k, g in group.items()
                     if g[m]['over_s'] > g[base]['over_s'] or g[m]['peak_C'] > g[base]['peak_C']]
            if not worse:
                continue
            print(f'<details><summary>{title} / {methods[base]} · 时长或峰温退步 {len(worse)} 组，按时长差列前 10 组'
                  '</summary><div><table><tr><th>负载 / J/K / mΩ / 滞后秒 / 时钟 / 扰动</th><th>超墙秒</th><th>峰温 °C</th></tr>')
            for _, key, a, b in sorted(worse, reverse=True)[:10]:
                print(f'<tr><td>{" / ".join(key)}</td><td>{a["over_s"]:.1f} → {b["over_s"]:.1f}</td>'
                      f'<td>{a["peak_C"]:.5f} → {b["peak_C"]:.5f}</td></tr>')
            print('</table></div></details>')
    print('<h2>恢复首点升流次数</h2><p>升流只统计中断前为正目标的恢复；恢复总数包括全部中断。</p>')
    for m, label in methods.items():
        print(f'<p>{label}：{sum(g[m]["up_on_resume"] for g in runs.values()):,} 次，'
              f'全部中断恢复 {sum(g[m]["resumes"] for g in runs.values()):,} 次。</p>')
    print('<p>息屏温墙 43°C，亮屏及游戏 40°C；每 100 毫秒按模型电芯温度严格高于温墙计时。'
          '无线附加热源和限流范围为合成假设。未模拟驱动拒写、协议变化或实际设备的温控行为。</p></body></html>')
    return bool(qualified)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--reserve', action='store_true', help='expect engine, brake and reserve rows')
    methods = RESERVE if parser.parse_args().reserve else METHODS
    sys.exit(0 if render(collect(sys.stdin, methods=methods), methods) else 3)
