"""Validate the four matched offline inertia runs per scenario."""
import argparse
import csv
import sys
from itertools import product
from statistics import mean

from thermal_adaptive import GAPS
from thermal_recovery import CLOCKS, HEADER, PROFILES

METHODS = dict(early_only='RC.12 基线', wait='仅等待', heat='仅余热', combined='等待＋余热')
FIELDS = HEADER + ['vetoes', 'relaxations']
CASE = ('pulse', '140', '24', '48', 'burst')
COUNTER = ('irregular', '125', '38', '18', 'regular')
PAIR = ('early_only', 'combined')


def grid():
    yield from product(PROFILES + ('train',), ('85', '110', '140'), ('24', '42'), ('12', '48'), CLOCKS)
    yield from product(('irregular',), ('95', '125'), ('28', '38'), ('18', '36', '54'),
                       ('regular', 'burst', 'shift_fail', 'shift_stall', 'check_mixed'))


def collect(stream, methods=METHODS, scenarios=grid, *, sensor=False, gaps=GAPS):
    reader = csv.reader(stream)
    fields = FIELDS + ['sensor'] if sensor else FIELDS
    if next(reader, None) != fields:
        raise ValueError('invalid inertia header')
    runs = {}
    for key in scenarios():
        group = runs[key] = {}
        game = key[0] in ('game', 'stress')
        for method in methods:
            row = next(reader, [])
            if len(row) != len(fields) or (*row[:5], *row[17:]) != key or row[5] != method:
                raise ValueError(f'expected {key} {method}')
            peak, over, soc, stop = map(float, row[6:10])
            edits, resumes, ups, cuts, guarded, vetoes, raises = map(int, row[10:17])
            if not (0 < peak < 90 and 0 <= over <= 7200 and 15 <= soc <= 100 and 0 <= stop <= 7200
                    and (not over or peak >= (40 if game else 43)) and resumes == gaps[key[4]]
                    and ups == 0 and 0 <= guarded <= resumes and 0 <= cuts <= edits and 0 <= raises <= edits
                    and vetoes >= 0 and (not vetoes or method != 'early_only')):
                raise ValueError(f'inconsistent metrics: {key} {method}')
            group[method] = dict(zip(FIELDS[6:], (peak, over, soc, stop, edits, resumes, ups,
                                                 cuts, guarded, vetoes, raises)))
            if game and group[method] != group[next(iter(methods))]:
                raise ValueError(f'game changed: {key} {method}')
    if next(reader, None) is not None:
        raise ValueError('extra inertia records')
    return runs


def read_traces(stream, runs, pair=PAIR):
    reader = csv.reader(stream)
    if next(reader, None) != 'profile,method,t_s,cell_C,target_mA,peak_C,over_ms'.split(','):
        raise ValueError('invalid trace header')
    traces = {}
    for method, key in product(pair, (CASE, COUNTER)):
        points = traces[key, method] = []
        peak = over = edits = 0
        for sec in range(7200):
            row = next(reader, [])
            if len(row) != 7 or row[:3] != [key[0], method, str(sec)]:
                raise ValueError(f'missing trace point {key} {method} {sec}')
            temp, target, high, ms = float(row[3]), int(row[4]), float(row[5]), int(row[6])
            if not (0 < temp <= high < 90 and 1000 <= target <= 12000 and ms in range(0, 1001, 100)):
                raise ValueError(f'invalid trace point {sec}')
            edits += sec > 0 and target != points[-1][1]
            peak = max(peak, high)
            over += ms
            points.append((temp, target))
        record = runs[key][method]
        if (peak, over/1000, edits) != (record['peak_C'], record['over_s'], record['edits']):
            raise ValueError(f'trace does not match summary: {key} {method}')
    if next(reader, None) is not None:
        raise ValueError('extra trace points')
    return traces


def chart(traces, key, end, pair=PAIR):
    def x(t):
        return 54 + (t-300)*540/(end-300)

    print('<svg viewBox="0 0 610 354" role="img" aria-label="模拟电芯温度与目标电流随时间变化">')
    for i, (label, low, high, ticks) in enumerate([
            ('模型电芯 °C', 41.8, 43.2, [42, 42.5, 43]),
            ('目标电流 A', 0.9, 3 if key == CASE else 1.5, [1, 2, 3] if key == CASE else [1, 1.2, 1.4])]):
        top = 30 + 158*i

        def y(v):
            return top + 120*(high-v)/(high-low)

        print(f'<text x="6" y="{top-12}">{label}</text>')
        for val in ticks:
            color = '#cc4336' if val == 43 else '#c7d6da'
            print(f'<path d="M54 {y(val):.1f}h540" stroke="{color}" stroke-dasharray="4 3"/>',
                  f'<text x="45" y="{y(val)+5:.1f}" text-anchor="end">{val}</text>')
        for method, color in zip(pair, ('#a55407', '#006e78')):
            points = traces[key, method]
            if i == 0:
                path = 'M' + ' '.join(f'{x(t):.1f},{y(points[t][0]):.1f}' for t in range(300, end+1, 3))
            else:
                path = f'M54,{y(points[300][1]/1000):.1f}'
                for t in range(301, end+1):
                    if points[t][1] != points[t-1][1]:
                        path += f'H{x(t):.1f}V{y(points[t][1]/1000):.1f}'
                path += 'H594'
            print(f'<path d="{path}" fill="none" stroke="{color}" stroke-width="2.4"/>')
    for j in range(6):
        t = 300 + (end-300)*j//5
        print(f'<text x="{x(t)}" y="327" text-anchor="middle">{t}</text>')
    print('<text x="270" y="350">经过时间 / 秒</text></svg>')


def table(groups):
    print('<div><table><tr><th>策略</th><th>超墙秒数</th><th>变化</th><th>超墙组数</th>',
          '<th>最高温 °C</th><th>平均末电量</th><th>时长增加</th><th>新增超墙</th><th>首点升流 / 恢复</th></tr>')
    base = [g['early_only']['over_s'] for g in groups]
    for method, label in METHODS.items():
        rows = [g[method] for g in groups]
        over = [r['over_s'] for r in rows]
        change = f'{100*(sum(over)/sum(base)-1):+.2f}%' if sum(base) and method != 'early_only' else '—'
        print(f'<tr><td>{label}</td><td>{sum(over):,.1f}</td><td>{change}</td>',
              f'<td>{sum(t > 0 for t in over)}/{len(rows)}</td><td>{max(r["peak_C"] for r in rows):.5f}</td>',
              f'<td>{mean(r["end_pct"] for r in rows):.3f}%</td><td>{sum(a > b for a,b in zip(over, base))}</td>',
              f'<td>{sum(a > 0 == b for a,b in zip(over, base))}</td>',
              f'<td>{sum(r["up_on_resume"] for r in rows)}/{sum(r["resumes"] for r in rows)}</td></tr>')
    print('</table></div>')


def render(runs, traces):
    print('''<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>潮汐 RC.13 · 热惯性恢复</title>
<style>body{max-width:980px;margin:auto;padding:18px;color:#17374a;font:16px/1.65 system-ui}
h1{font-size:1.5em}h2{font-size:1.2em}small,summary{color:#006e78}summary{cursor:pointer}
div{overflow:auto;margin:10px 0 18px}table{border-collapse:collapse;font-size:14px;white-space:nowrap;width:100%}
th,td{padding:8px;text-align:right;border-bottom:1px solid #dce6eb}th{background:#e7f5ef}
th:first-child,td:first-child{text-align:left;background:#eef5fa;position:sticky;left:0}
svg{display:block;max-width:720px;width:100%;margin:auto;fill:#17374a;font-size:15px}</style>
<small>ChargePilot-tide / RC.13 · 仅合成数据，未接入实机</small>
<h1>延后升流，下一次负载突变时会更凉吗？</h1>
<p>RC.12 基线在高风险失联时 5 秒收紧，最迟 10 秒降到底。另三种方案在此基础上，只在息屏非游戏时暂缓已有升流建议，
分别使用自适应等待与慢升判断、电流平方的余热估算，或两者并用。仍然立即接受更低上限和停充。</p>
<p>每条仿真两小时，从 15% 起充。表格可横滑。超墙按模拟电芯严格超过温墙计时，每 0.1 秒统计；
变化与退步均相对基线。首点升流不含从停充恢复，不代表后续不会升流。</p>''')
    for key, title, end in [(CASE, '旧反例 · 连续四次断采后遇到下一轮脉冲', 2250),
                            (COUNTER, '新反例 · 没有断采也会卡在下限附近', 1500)]:
        print(f'<h2>{title}</h2><small>{" / ".join(key)} · 43°C</small>')
        table([runs[key]])
        if traces:
            print('<b style="color:#a55407">— RC.12 基线</b>　<b style="color:#006e78">— 等待＋余热</b>　红虚线：温墙')
            chart(traces, key, end)
            print('<small>局部放大，温度每 3 秒绘一点，电流保留每次目标变化；表格为整段两小时。</small>')
        if key == CASE:
            print('<p>此例参与调参。仅等待已能避免本例超墙，但组合方案峰温距墙不足 0.02°C，小于传感器的 0.1°C 量化步长。</p>')
        else:
            print('<p>组合方案在第 241 秒降到 1.15 A，之后离 1 A 下限只差 150 mA，不足原观察器的 200 mA 降流门槛。'
                  '基线先升至 1.35 A，却能在第 641 秒降到 1 A。局部少升流不保证整段发热更少。</p>')
    for title, scenes in [('独立验证 · 不等间隔突变，43°C', ('irregular',)),
                          ('连续突变 · 八轮双脉冲，43°C', ('train',)),
                          ('原息屏工况 · 含无中断对照，43°C', PROFILES[:3]),
                          ('游戏与压力 · 不启用新逻辑，40°C', PROFILES[3:])]:
        cases = [(k, g) for k, g in runs.items() if k[0] in scenes]
        print(f'<h2>{title}</h2>')
        table([g for _, g in cases])
        worse = sorted(((g['combined']['over_s']-g['early_only']['over_s'], k) for k, g in cases
                        if g['combined']['over_s'] > g['early_only']['over_s']), reverse=True)
        if worse:
            print(f'<details><summary>组合方案超墙更久的 {len(worse)} 组</summary><ol>')
            for delta, k in worse:
                print(f'<li>{" / ".join(k)}：+{delta:.1f} 秒</li>')
            print('</ol></details>')
    print('<p>工况标识：负载 / 热容 J/K / 内阻 mΩ / 传感器滞后秒数 / 时钟。独立验证使用冻结参数后的新组合，'
          '仍是同一个热模型。结果不支持直接启用，不能作为实机温控保证。</p></html>')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--trace', type=argparse.FileType('r'))
    args = parser.parse_args()
    runs = collect(sys.stdin)
    render(runs, read_traces(args.trace, runs) if args.trace else None)
