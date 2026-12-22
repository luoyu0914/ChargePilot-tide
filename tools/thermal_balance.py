"""Check the RC.15 sensor matrix and replay the slow-clock counterexample."""
import argparse
import csv
import sys
from itertools import product
from statistics import mean

import thermal_inertia as inertia
import thermal_steps as steps

METHODS = dict(combined='RC.13', paced='RC.14', plateau='仅平台保护', faster='仅效率补偿', balanced='两者组合')
SENSORS = dict(clean='无额外误差', low='偏低 0.3°C', high='偏高 0.3°C', noise='抖动',
               low_noise='偏低＋抖动', high_noise='偏高＋抖动')
CASE = ('pulse', '140', '24', '12', 'drift', 'normal')


def grid():
    for key in steps.grid():
        yield (*key, 'normal')
    yield from product(('steady', 'pulse', 'ramp', 'irregular'), ('100', '130'), ('27', '39'),
                       ('24', '72'), ('regular', 'burst', 'long_fail', 'check_mixed'), SENSORS)


def collect(stream):
    return inertia.collect(stream, METHODS, grid, sensor=True)


def read_trace(stream, runs):
    reader = csv.reader(stream)
    if next(reader, None) != 'method,t_ms,dt_ms,cell_C,sensor_C,target_mA,peak_C,over_ms'.split(','):
        raise ValueError('invalid balance trace')
    traces = {}
    for method in ('paced', 'plateau', 'balanced'):
        points = traces[method] = []
        elapsed = edits = over = peak = 0
        seed = 20261221
        while elapsed < 7200000:
            row = next(reader, [])
            if len(row) != 8 or row[0] != method or int(row[1]) != elapsed:
                raise ValueError(f'missing {method} point at {elapsed}')
            seed = (1664525*seed + 1013904223) & 0xffffffff
            dt = min(7200000-elapsed, 900 + 100*(seed >> 30))
            temp, sensor, ma, high, ms = float(row[3]), float(row[4]), int(row[5]), float(row[6]), int(row[7])
            if not (int(row[2]) == dt and 0 < temp <= high < 90 and 0 < sensor < 55
                    and 1000 <= ma <= 12000 and ms in range(0, dt+1, 100)):
                raise ValueError(f'invalid point at {elapsed}')
            edits += elapsed > 0 and ma != points[-1][3]
            peak = max(peak, high)
            over += ms
            points.append((elapsed/1000, temp, sensor, ma))
            elapsed += dt
        record = runs[CASE][method]
        if (peak, over/1000, edits) != (record['peak_C'], record['over_s'], record['edits']):
            raise ValueError(f'trace summary mismatch: {method}')
    if next(reader, None) is not None:
        raise ValueError('extra balance trace data')
    return traces


def table(groups):
    print('<div><table><tr><th>策略</th><th>超墙总秒数</th><th>超墙组数</th><th>平均末电量</th>'
          '<th>时长增加</th><th>其中新增</th><th>最高温 °C</th><th>峰温升高</th><th>目标变更次数</th></tr>')
    for method, label in METHODS.items():
        rows = [g[method] for g in groups]
        worse = [g for g in groups if g[method]['over_s'] > g['paced']['over_s']]
        print(f'<tr><td>{label}</td><td>{sum(r["over_s"] for r in rows):,.1f}</td>'
              f'<td>{sum(r["over_s"] > 0 for r in rows)}/{len(rows)}</td>'
              f'<td>{mean(r["end_pct"] for r in rows):.4f}%</td><td>{len(worse)}</td>'
              f'<td>{sum(not g["paced"]["over_s"] for g in worse)}</td>'
              f'<td>{max(r["peak_C"] for r in rows):.5f}</td>'
              f'<td>{sum(g[method]["peak_C"] > g["paced"]["peak_C"] for g in groups)}</td>'
              f'<td>{sum(r["edits"] for r in rows)}</td></tr>')
    print('</table></div>')


def regressions(cases, method):
    rows = []
    for key, group in cases.items():
        base, row = group['paced'], group[method]
        if row['over_s'] > base['over_s']:
            rows.append((row['over_s']-base['over_s'], key, base, row))
    if not rows:
        print(f'<p>{METHODS[method]}：没有超墙时间增加的工况。</p>')
        return
    rows.sort(reverse=True)
    print(f'<details><summary>{METHODS[method]} · {len(rows)} 组超墙更久，最多增加 {rows[0][0]:.1f} 秒</summary>'
          '<div><table><tr><th>工况</th><th>RC.14 秒</th><th>本方案秒</th><th>增加秒数</th>'
          '<th>末电量变化（百分点）</th></tr>')
    for delta, key, base, row in rows:
        flag = '新增 · ' if not base['over_s'] else ''
        print(f'<tr><td>{flag}{" / ".join(key)}</td><td>{base["over_s"]:.1f}</td>'
              f'<td>{row["over_s"]:.1f}</td><td>+{delta:.1f}</td>'
              f'<td>{row["end_pct"]-base["end_pct"]:+.3f}</td></tr>')
    print('</table></div></details>')


def chart(traces):
    def x(t):
        return 54 + (t-600)*540/1650

    cut = next(p[0] for p, q in zip(traces['plateau'], traces['paced']) if p[3] != q[3])
    print('<svg viewBox="0 0 624 372" role="img" aria-label="慢采样脉冲：模型电芯温度与目标电流">')
    for i, (label, low, high, ticks) in enumerate([
            ('模型电芯 °C', 42.3, 43.1, (42.4, 42.6, 42.8, 43)),
            ('目标电流 A', 0.9, 2.5, (1, 1.5, 2, 2.5))]):
        top = 32 + 172*i

        def y(val):
            return top + 128*(high-val)/(high-low)

        print(f'<text x="6" y="{top-14}">{label}</text>')
        for val in ticks:
            color = '#c63137' if val == 43 else '#cad7de'
            print(f'<path d="M54 {y(val):.1f}h540" stroke="{color}" stroke-dasharray="4 3"/>'
                  f'<text x="45" y="{y(val)+5:.1f}" text-anchor="end">{val}</text>')
        print(f'<path d="M{x(cut):.1f} {top}v128" stroke="#6d5798" stroke-dasharray="3 4"/>')
        for method, color in [('paced', '#ad5000'), ('plateau', '#007575')]:
            pts = [p for p in traces[method] if 600 <= p[0] <= 2250]
            if not i:
                path = 'M' + ' L'.join(f'{x(p[0]):.1f} {y(p[1]):.2f}' for p in pts)
            else:
                path = f'M{x(pts[0][0]):.1f} {y(pts[0][3]/1000):.1f}'
                for prev, p in zip(pts, pts[1:]):
                    if prev[3] != p[3]:
                        path += f'H{x(p[0]):.1f}V{y(p[3]/1000):.1f}'
                path += f'H{x(pts[-1][0]):.1f}'
            print(f'<path fill="none" stroke="{color}" stroke-width="2.4" d="{path}"/>')
    for t in (600, cut, 1350, 1800, 2250):
        print(f'<text x="{x(t):.1f}" y="354" text-anchor="middle">{t:g} s</text>')
    print('</svg>')


def sensor_table(check):
    print('<h2>读数偏差的影响</h2><p>每行重复相同的 128 组负载、热参数与采样时序，仅改传感器输入。'
          '抖动为量化后按物理时间加入的 −0.1、0 或 +0.1°C。累计时长按模型电芯统计。</p>'
          '<div><table><tr><th>读数</th><th>RC.14 秒</th><th>仅平台秒</th><th>组合秒</th>'
          '<th>组合超墙组数</th><th>组合新增</th><th>组合末电量</th></tr>')
    for sensor, label in SENSORS.items():
        groups = [g for k, g in check.items() if k[-1] == sensor]
        print(f'<tr><td>{label}</td>')
        for m in ('paced', 'plateau', 'balanced'):
            print(f'<td>{sum(g[m]["over_s"] for g in groups):,.1f}</td>')
        print(f'<td>{sum(g["balanced"]["over_s"] > 0 for g in groups)}</td>'
              f'<td>{sum(g["balanced"]["over_s"] > 0 == g["paced"]["over_s"] for g in groups)}</td>'
              f'<td>{mean(g["balanced"]["end_pct"] for g in groups):.3f}%</td></tr>')
    print('</table></div>')


def render(runs, traces):
    dev = {k: g for k, g in runs.items() if k[-1] == 'normal' and k[0] not in ('game', 'stress')}
    check = {k: g for k, g in runs.items() if k[-1] != 'normal'}
    loss = mean(g['combined']['end_pct']-g['balanced']['end_pct'] for g in dev.values())
    print('''<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>潮汐 RC.15 · 平台保护与效率补偿</title>
<style>
body{max-width:960px;margin:auto;padding:18px;color:#163448;font:16px/1.65 system-ui}
h1{font-size:1.5em}h2{font-size:1.2em;margin-top:1.8em}small,summary{color:#006d72}
aside{background:#fff4e6;border-left:4px solid #ad5000;padding:12px}summary{padding:6px 0;cursor:pointer}
div{overflow:auto;margin:14px 0}table{font-size:14px;white-space:nowrap;border-collapse:collapse;width:100%}
th,td{padding:8px;text-align:right;border-bottom:1px solid #d6e3e9}th{background:#e4f5f1}
th:first-child,td:first-child{position:sticky;left:0;text-align:left;background:#eef5fa}details td{position:static!important}
svg{display:block;max-width:720px;width:100%;margin:auto;fill:#163448;font-size:15px}
</style></head><body><small>ChargePilot-tide / RC.15 · 离线实验，不是实机配置</small>
<h1>读数停在 42.5°C 时，是否还要降流？</h1>''')
    print(f'<aside>组合策略在开发集的平均末电量比 RC.13 少 <b>{loss:.3f} 个百分点</b>，'
          f'目标为不超过 1 个百分点，{"未达标" if loss > 1 else "达标"}。'
          '单看超墙总时间会遗漏变差的工况，不能据此启用实机控制。</aside>')
    print('''<p>平台保护：距墙不超过 0.5°C，目标至少 2 A，读数与目标持续不变 300 秒后，在决策点减 100 mA，同一平台只减一次。
效率补偿：低电流且持续有温度余量时，试验放宽已获准的升流步幅与等待时间，再对回温收紧。两项分别在 RC.14 上试验。</p>
<h2>慢采样反例 · 脉冲负载，无断采</h2>
<p>RC.14 从第 652.6 秒起保持 2.1 A，传感器一直报 42.5°C，直到 1883.8 秒才报 42.6°C。平台保护在第 953 秒将目标降到 2 A。
下表统计完整两小时，曲线仅放大第 600 至 2250 秒。</p>''')
    if traces:
        print('<p><b style="color:#ad5000">— RC.14</b>　<b style="color:#007575">— 仅平台保护</b>　红虚线：43°C　紫虚线：首次分歧</p>')
        chart(traces)
    table([runs[CASE]])
    print('''<p>峰温离墙不足一个 0.1°C 的量化步长。图中是模拟电芯，不是传感器读数。</p>
<p>从 15% 起充，每 0.1 秒累计模型电芯严格高于 43°C 的时间。时长增加、峰温升高、末电量变化均按同工况对比 RC.14。
新增指 RC.14 未超墙而对照方案超墙。表格可横滑，明细按负载 / 热容 J/K / 内阻 mΩ / 滞后秒数 / 采样时序 / 读数误差排列。</p>''')
    for label, cases in [('开发集 · 息屏', dev), ('冻结参数后验证 · 含 128 组无额外误差对照', check)]:
        print(f'<h2>{label} · {len(cases)} 组</h2>')
        table(cases.values())
        for method in ('plateau', 'balanced'):
            regressions(cases, method)
    sensor_table(check)
    print(f'<p>共 {len(runs)} 组 × {len(METHODS)} 种策略。另有 {len(runs)-len(dev)-len(check)} 组游戏与压力场景使用 40°C 温墙，'
          '五种策略指标完全一致，不计入息屏均值。'
          f'每种策略共 {sum(g["paced"]["resumes"] for g in runs.values())} 次断采恢复，正目标首点升流为 0。'
          '全部使用同一热模型和确定性扰动，不能代表实际设备的误差分布或安全边界。</p></body></html>')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--trace', type=argparse.FileType('r'))
    args = parser.parse_args()
    runs = collect(sys.stdin)
    render(runs, read_trace(args.trace, runs) if args.trace else None)
