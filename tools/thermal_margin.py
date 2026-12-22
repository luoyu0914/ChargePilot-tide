"""Check the RC.16 paired runs, including sensor drift unseen during tuning."""
import argparse
import csv
import sys
from itertools import product
from statistics import mean

import thermal_balance as balance
import thermal_inertia as inertia

METHODS = dict(combined='RC.13', plateau='RC.15 仅平台', balanced='RC.15 组合',
               confidence='动态余量', forecast='再加预测', efficient='再加低电流恢复', recheck='再加失联复查')
FRESH = dict(clean='无额外误差', low='偏低 0.3°C', wander='缓变偏低', wander_noise='缓变偏低＋抖动')
STALL = ('pulse', '135', '30', '85', 'shift_stall', 'clean')
EDGE = ('pulse', '98', '29', '45', 'edge_fail', 'wander')
CASES = [('pulse', '100', '27', '24', 'regular', 'noise'),
         ('ramp', '130', '39', '72', 'regular', 'low'), STALL, EDGE]
TRACED = ('plateau', 'balanced', 'efficient', 'recheck')
STALL_WINDOWS = ((52, 56), (166, 173), (402, 414), (950, 968), (2320, 2345), (3790, 3835), (5830, 5920))
EDGE_WINDOWS = ((119, 123), (181, 189), (381, 386), (987, 996), (2130, 2136), (3981, 3991))
WINDOWS = dict(regular=(), shift_stall=STALL_WINDOWS, edge_fail=EDGE_WINDOWS, edge_stall=EDGE_WINDOWS)


def validation():
    return product(('steady', 'pulse', 'ramp', 'holdout'), ('105', '135'), ('30', '44'), ('33', '85'),
                   ('regular', 'burst', 'long_fail', 'shift_stall'), FRESH)


def cross_check():
    return product(('pulse', 'ramp', 'train', 'irregular'), ('98', '138'), ('29', '41'), ('45', '90'),
                   ('edge_fail', 'edge_stall'), FRESH)


def grid():
    yield from balance.grid()
    yield from validation()
    yield from cross_check()


def collect(stream):
    gaps = dict(inertia.GAPS, edge_fail=6, edge_stall=6)
    runs = inertia.collect(stream, METHODS, grid, sensor=True, gaps=gaps)
    for key, g in runs.items():
        if not gaps[key[4]] and g['efficient'] != g['recheck']:
            raise ValueError(f'changed without a gap: {key}')
    return runs


def read_trace(stream, runs, *, methods=TRACED, cases=CASES, outages=WINDOWS, with_heat=False):
    reader = csv.reader(stream)
    fields = 'profile,clock,method,t_s,cell_C,sensor_C,target_mA,peak_C,over_ms,timeout_s'.split(',')
    if with_heat:
        fields.extend(('joule_J', 'end_pct', 'cell_J_K', 'mOhm', 'lag_s', 'sensor'))
    if next(reader, None) != fields:
        raise ValueError('invalid margin trace')
    traces = {}
    for method, key in product(methods, cases):
        points = traces[key, method] = []
        windows = outages[key[4]]
        edits = over = peak = 0
        soc = 15
        for sec in range(7200):
            row = next(reader, [])
            if len(row) != len(fields) or row[:4] != [key[0], key[4], method, str(sec)]:
                raise ValueError(f'missing {key} {method} point at {sec}')
            missing = any(a <= sec < b for a, b in windows)
            cell, ma, high, ms, timeout = float(row[4]), int(row[6]), float(row[7]), int(row[8]), int(row[9])
            sensor = None if not row[5] else float(row[5])
            if not (0 < cell <= high < 90 and (sensor is None) == missing and (missing or 0 < sensor < 55)
                    and 1000 <= ma <= 12000 and ms in range(0, 1001, 100) and (not ms or high >= 43)
                    and (timeout in (5, 10) if sec else timeout == 0)):
                raise ValueError(f'invalid point at {sec}')
            if missing and (ma > points[-1][2] or timeout != points[-1][3]
                            or (key[4].endswith('_stall') and ma != points[-1][2])):
                raise ValueError(f'invalid action during gap at {sec}')
            if not missing and sec and points[-1][1] is None and ma > points[-1][2]:
                raise ValueError(f'increased on first good poll at {sec}')
            edits += sec > 0 and ma != points[-1][2]
            peak = max(peak, high)
            over += ms
            point = (cell, sensor, ma, timeout)
            if with_heat:
                if tuple(row[12:]) != (*key[1:4], key[5]):
                    raise ValueError(f'wrong thermal case at {sec}')
                heat, end = map(float, row[10:12])
                # One second, 6 Ah cell. Mean(I)^2 <= mean(I^2) <= 12 A * mean(I).
                # Two rounded SOC readings contribute at most 0.0000216 A error.
                amps = (end-soc)*216
                resistance = int(key[2])/1000
                if not (soc <= end <= 100 and amps <= 12.000022 and
                        resistance*max(0, amps-0.000022)**2-5e-9 <= heat <= resistance*12*(amps+0.000022)+5e-9
                        and heat >= 0):
                    raise ValueError(f'invalid heat or charge at {sec}')
                point += (ms, heat, end)
                soc = end
            points.append(point)
        record = runs[key][method]
        if ((peak, over/1000, edits) != (record['peak_C'], record['over_s'], record['edits']) or
                (with_heat and soc != record['end_pct'])):
            raise ValueError(f'trace summary mismatch: {key} {method}')
    if next(reader, None) is not None:
        raise ValueError('extra margin trace data')
    return traces


def table(groups, methods=METHODS, base='plateau'):
    print('<div><table><tr><th>策略</th><th>超墙总秒数</th><th>超墙组数</th><th>平均末电量</th>'
          '<th>时长增加</th><th>其中新增</th><th>最高温 °C</th><th>峰温升高</th><th>目标变更</th></tr>')
    for method, label in methods.items():
        rows = [g[method] for g in groups]
        worse = [g for g in groups if g[method]['over_s'] > g[base]['over_s']]
        print(f'<tr><td>{label}</td><td>{sum(r["over_s"] for r in rows):,.1f}</td>'
              f'<td>{sum(r["over_s"] > 0 for r in rows)}/{len(rows)}</td>'
              f'<td>{mean(r["end_pct"] for r in rows):.4f}%</td><td>{len(worse)}</td>'
              f'<td>{sum(not g[base]["over_s"] for g in worse)}</td>'
              f'<td>{max(r["peak_C"] for r in rows):.5f}</td>'
              f'<td>{sum(g[method]["peak_C"] > g[base]["peak_C"] for g in groups)}</td>'
              f'<td>{sum(r["edits"] for r in rows):,}</td></tr>')
    print('</table></div>')


def details(cases, base, *, candidate='recheck', title='复查版', methods=METHODS):
    rows = []
    for key, group in cases.items():
        old, new = group[base], group[candidate]
        if new['over_s'] > old['over_s']:
            rows.append((new['over_s']-old['over_s'], key, old, new))
    label = '不复查' if base == 'efficient' else methods[base]
    print(f'<details><summary>{title}比{label}超墙更久：{len(rows)} 组，其中新增 '
          f'{sum(not old["over_s"] for _, _, old, _ in rows)} 组</summary>')
    if rows:
        print(f'<div><table><tr><th>工况</th><th>对照秒</th><th>{title.removesuffix("版")}秒</th><th>增加秒</th>'
              '<th>末电量差（百分点）</th></tr>')
        for delta, key, old, new in sorted(rows, reverse=True):
            flag = '新增 · ' if not old['over_s'] else ''
            print(f'<tr><td>{flag}{" / ".join(key)}</td><td>{old["over_s"]:.1f}</td>'
                  f'<td>{new["over_s"]:.1f}</td><td>+{delta:.1f}</td>'
                  f'<td>{new["end_pct"]-old["end_pct"]:+.3f}</td></tr>')
        print('</table></div>')
    print('</details>')


def split_table(cases, column, labels):
    print('<div><table><tr><th>分组</th><th>组数</th><th>仅平台秒</th><th>无复查秒</th>'
          '<th>复查版秒</th><th>复查版末电量</th><th>较平台（百分点）</th></tr>')
    for value, label in labels.items():
        groups = [g for k, g in cases.items() if k[column] == value]
        print(f'<tr><td>{label}</td><td>{len(groups)}</td>')
        for method in ('plateau', 'efficient', 'recheck'):
            print(f'<td>{sum(g[method]["over_s"] for g in groups):,.1f}</td>')
        print(f'<td>{mean(g["recheck"]["end_pct"] for g in groups):.3f}%</td>'
              f'<td>{mean(g["recheck"]["end_pct"]-g["plateau"]["end_pct"] for g in groups):+.3f}</td></tr>')
    print('</table></div>')


def chart(traces, key, start, end, ticks, current_ticks, *, comparison=None, outages=WINDOWS):
    def x(t):
        return 54 + (t-start)*540/(end-start)

    if comparison is None:
        ref = 'efficient' if key in (STALL, EDGE) else 'balanced'
        comparison = (ref, '未复查' if ref == 'efficient' else 'RC.15 组合', 'recheck', 'RC.16 复查')
    ref, label, candidate, title = comparison
    wall = '红虚线：43°C' if 43 in ticks else '局部放大，43°C 温墙在图外'
    print(f'<p><b style="color:#a84b05">— {label}</b>　<b style="color:#00746d">— {title}</b>　'
          f'{wall}</p><svg viewBox="0 0 624 360" role="img" aria-label="电芯温度与目标电流局部时序">')
    for i, (name, values) in enumerate([('模型电芯 °C', ticks), ('目标电流 A', current_ticks)]):
        top = 34 + 162*i
        span = values[-1]-values[0]

        def y(v):
            return top + 120*(values[-1]-v)/span

        print(f'<text x="4" y="{top-16}">{name}</text>')
        for a, b in outages[key[4]]:
            if start <= a < b <= end:
                print(f'<rect x="{x(a):.1f}" y="{top}" width="{x(b)-x(a):.1f}" height="120" fill="#e6def5"/>')
        for val in values:
            color = '#cd3b32' if not i and val == 43 else '#c7d6dd'
            print(f'<path d="M54 {y(val):.1f}h540" stroke="{color}" stroke-dasharray="4 3"/>'
                  f'<text x="45" y="{y(val)+5:.1f}" text-anchor="end">{val}</text>')
        for method, color in [(ref, '#a84b05'), (candidate, '#00746d')]:
            pts = traces[key, method]
            if not i:
                path = 'M' + ' L'.join(f'{x(t):.1f} {y(pts[t][0]):.2f}' for t in range(start, end+1))
            else:
                path = f'M54 {y(pts[start][2]/1000):.1f}'
                for t in range(start+1, end+1):
                    if pts[t][2] != pts[t-1][2]:
                        path += f'H{x(t):.1f}V{y(pts[t][2]/1000):.1f}'
                path += 'H594'
            print(f'<path fill="none" stroke="{color}" stroke-width="2.4" d="{path}"/>')
    for t in range(start, end+1, (end-start)//5):
        print(f'<text x="{x(t):.1f}" y="341" text-anchor="middle">{t} s</text>')
    print('</svg>')


def stall_table(traces):
    print('<div><table><tr><th>时刻</th><th>复查版读数</th><th>仅平台</th><th>未复查</th><th>复查版</th></tr>')
    for sec in (146, 147, 165, 166, 172, 173, 193, 214):
        sensor = traces[STALL, 'recheck'][sec][1]
        reading = '调度卡顿' if sensor is None else f'{sensor:.1f}°C'
        print(f'<tr><td>{sec} s</td><td>{reading}</td>')
        for method in ('plateau', 'efficient', 'recheck'):
            _, _, ma, timeout = traces[STALL, method][sec]
            print(f'<td>{ma} mA / {timeout} s</td>')
        print('</tr>')
    print('</table></div>')


def render(runs, traces):
    fresh = {k: runs[k] for k in validation()}
    edge = {k: runs[k] for k in cross_check()}
    dev = {k: g for k, g in runs.items() if k[-1] == 'normal' and k[0] not in ('game', 'stress')}
    previous = {k: g for k, g in runs.items() if k[-1] != 'normal' and k not in fresh and k not in edge}
    loss = mean(g['combined']['end_pct']-g['recheck']['end_pct'] for g in dev.values())
    print('''<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>潮汐 RC.16 · 动态余量与失联保护</title>
<style>
body{max-width:960px;margin:auto;padding:18px;color:#163448;font:16px/1.65 system-ui}
h1{font-size:1.5em}h2{font-size:1.2em;margin-top:1.8em}small,summary{color:#006d72}
aside{background:#fff4e6;border-left:4px solid #ad5000;padding:12px}summary{padding:6px 0;cursor:pointer}
div{overflow:auto;margin:14px 0}table{font-size:14px;white-space:nowrap;border-collapse:collapse;width:100%}
th,td{padding:8px;text-align:right;border-bottom:1px solid #d6e3e9}th,tr:last-child{background:#e4f5f1}
th:first-child,td:first-child{position:sticky;left:0;text-align:left;background:#eef5fa}details td:first-child{position:static}
svg{display:block;max-width:720px;width:100%;margin:auto;fill:#163448;font-size:15px}
</style></head><body><small>ChargePilot-tide / RC.16 · 纯离线模拟，不是设备测量或实机配置</small>
<h1>为什么提前降流，失联后反而更热？</h1>''')
    before, after = runs[STALL]['efficient'], runs[STALL]['recheck']
    print(f'<aside>7 秒卡顿反例：复查失联风险后，超墙时间从 <b>{before["over_s"]:.1f} 秒</b>降至 '
          f'<b>{after["over_s"]:.1f} 秒</b>。开发集平均末电量比 RC.13 少 <b>{loss:.3f} 个百分点</b>，'
          f'目标 ≤1 个百分点，{"未达标" if loss > 1 else "达标"}。不能据此启用实机控制。</aside>')
    print('''<p>在脉冲负载、85 秒传感器时间常数下，第 147 秒的预测把目标从 6150 再降到 5150 mA。
降至 6 A 以下后，原风险判定在第 165 秒不再满足电流条件。随后调度在第 166 至 172 秒停顿，执行不了任何补救。</p>
<p>修正：额外降流后的 40 秒内，使用降流前的建议再评估一次失联风险，只能把首次收紧提前到 5 秒，不恢复旧电流。
第 173 秒唤醒时已距上次有效读数 8 秒，复查版把 5150 mA 降至 3075 mA。下表为目标 / 当时的失联首道保护时限，卡顿期保留上一值。</p>''')
    if traces:
        stall_table(traces)
        chart(traces, STALL, 120, 420, (42, 42.5, 43, 43.2), (0, 2, 4, 6, 8, 10))
        print('<small>紫色区域为调度卡顿。曲线是逐秒模型电芯和目标电流，缺采不补传感器读数。表格统计完整两小时。</small>')
    print('''<h2>怎样读这些对照</h2><p>从 15% 起充，按 0.1 秒累计模型电芯严格高于 43°C 的时间，不按传感器报告温度统计。
以 RC.15 仅平台为主对照。时长增加和峰温升高按组计；新增指原本未超墙、本次超墙。表格可横滑。</p>
<p>后三步在动态余量基础上逐层叠加。动态余量看近 40 点抖动、温升和均方根电流，不能校准固定偏差。
预测按近 30 个间隔的实际时间估算未来 60 秒温升和额外电流发热。低电流恢复仅试验放宽符合条件的升流建议。
失联复查是看到上述反例后加入的单独修正，原候选列保留。</p>''')
    table([runs[STALL]])
    print('<h2>修正后交叉验证 · 256 组</h2><p>采用新热参数和六个中断窗口，成对施加读数失败与调度卡顿。'
          '这批工况没有用于调参。需同时看两个对照：复查版相对于仅平台，以及相对于未复查版本。</p>')
    table(edge.values())
    split_table(edge, 4, dict(edge_fail='读取失败', edge_stall='调度卡顿'))
    print('<small>工况依次为负载 / 热容 J/K / 内阻 mΩ / 时间常数 s / 采样时序 / 读数误差。</small>')
    details(edge, 'plateau')
    details(edge, 'efficient')
    print('<h2>复查后新增的反例 · 缓变偏低＋读数失败</h2>')
    if traces:
        old, new = (traces[EDGE, m] for m in ('efficient', 'recheck'))
        print(f'<p>首次目标分歧发生在第 123 秒恢复时：未复查 {old[123][2]} mA，复查版 {new[123][2]} mA。'
              f'超墙出现在更晚的负载脉冲。第 3840 秒两者目标均为 {new[3840][2]} mA，'
              f'均读到 {new[3840][1]:.1f}°C，模拟电芯分别为 {old[3840][0]:.3f}°C 和 {new[3840][0]:.3f}°C。'
              '不能把两小时总差值归因于失联瞬间。</p>')
        chart(traces, EDGE, 3200, 3950, (42, 42.5, 43, 43.2), (0, 1, 2, 3))
    table([runs[EDGE]])
    print('<h2>首次冻结后验证 · 512 组</h2><p>此批用于发现失联反例，对最后一行只算回测。缓变偏差每 40 分钟从 0 变到 −0.4°C 再回到 0，叠加抖动时使用新种子。</p>')
    table(fresh.values())
    split_table(fresh, -1, FRESH)
    details(fresh, 'plateau')
    print('<h2>原传感器矩阵 · 768 组</h2><p>本轮已用作开发集。每种读数条件各 128 组，只有模拟测量受扰。</p>')
    table(previous.values())
    split_table(previous, -1, balance.SENSORS)
    details(previous, 'plateau')
    print('<h2>原息屏开发集 · 600 组</h2><p>电量目标只用这一批与 RC.13 对比。不同批次不混算。</p>')
    table(dev.values())
    split_table(dev, 0, dict(steady='恒定', pulse='脉冲', ramp='渐变', train='双脉冲', irregular='不等间隔', holdout='错峰'))
    details(dev, 'plateau')
    for key, title, start, end, temp, current in [
            (CASES[0], '旧反例 · 脉冲负载＋读数抖动', 1500, 2400, (42, 42.5, 43, 43.2), (0, 1, 2, 3)),
            (CASES[1], '渐变负载 · 偏低 0.3°C＋72 秒滞后', 0, 900, (38, 40, 42, 43, 44), (0, 4, 8, 12))]:
        print(f'<h2>{title}</h2>')
        if traces:
            chart(traces, key, start, end, temp, current)
        table([runs[key]])
    print(f'<p>共 {len(runs)} 组 × {len(METHODS)} 种策略。216 组游戏与压力使用 40°C 温墙，指标一致，不计入息屏均值。'
          f'每种策略 {sum(g["plateau"]["resumes"] for g in runs.values())} 次断采恢复，正目标首点升流均为 0。'
          '所有批次共用同一热模型，不能代表设备故障率、充电速度或安全边界。</p></body></html>')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--trace', type=argparse.FileType('r'))
    args = parser.parse_args()
    runs = collect(sys.stdin)
    render(runs, read_trace(args.trace, runs) if args.trace else None)
