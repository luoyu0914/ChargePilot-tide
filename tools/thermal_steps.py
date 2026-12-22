"""Validate the staged floor, hysteresis and recovery experiments."""
import argparse
import sys
from itertools import product
from statistics import mean

import thermal_inertia as inertia

METHODS = dict(early_only='RC.12', combined='RC.13', floor='加下限保护',
               hysteresis='再加防抖', paced='RC.14 全部')
PAIR = ('combined', 'paced')


def grid():
    yield from inertia.grid()
    yield from product(('holdout',), ('90', '120', '150'), ('26', '36', '46'), ('16', '52'),
                       ('regular', 'drift', 'long_fail', 'long_stall', 'shift_fail', 'check_mixed'))


def collect(stream):
    return inertia.collect(stream, METHODS, grid)


def regressions(runs):
    return [(k, g) for k, g in runs.items() if k[0] != 'holdout'
            and g['combined']['over_s'] > g['early_only']['over_s']]


def table(groups):
    print('<div><table><tr><th>策略</th><th>超墙总秒数</th><th>相比 RC.13</th><th>超墙组数</th>',
          '<th>最高温 °C</th><th>平均末电量</th><th>时长增加</th><th>峰温升高</th>',
          '<th>目标变更</th><th>首点升流 / 恢复</th></tr>')
    base = sum(g['combined']['over_s'] for g in groups)
    for method, label in METHODS.items():
        rows = [g[method] for g in groups]
        over = sum(r['over_s'] for r in rows)
        change = f'{100*(over/base-1):+.2f}%' if base and method != 'combined' else '—'
        print(f'<tr><td>{label}</td><td>{over:,.1f}</td><td>{change}</td>',
              f'<td>{sum(r["over_s"] > 0 for r in rows)}/{len(rows)}</td>',
              f'<td>{max(r["peak_C"] for r in rows):.5f}</td><td>{mean(r["end_pct"] for r in rows):.3f}%</td>')
        for field in ('over_s', 'peak_C'):
            print(f'<td>{sum(g[method][field] > g["combined"][field] for g in groups)}</td>')
        print(f'<td>{sum(r["edits"] for r in rows)}</td>',
              f'<td>{sum(r["up_on_resume"] for r in rows)}/{sum(r["resumes"] for r in rows)}</td></tr>')
    print('</table></div>')


def details(title, cases, baseline='combined', field='over_s'):
    print(f'<details><summary>{title} · {len(cases)} 组</summary><div><table>',
          '<tr><th>工况</th><th>RC.12</th><th>RC.13</th><th>加下限保护</th><th>再加防抖</th>',
          '<th>RC.14</th><th>末电量变化（百分点）</th></tr>')
    digits = 1 if field == 'over_s' else 5
    for key, g in sorted(cases, key=lambda item: item[1]['paced'][field]-item[1][baseline][field], reverse=True):
        print(f'<tr><td>{" / ".join(key)}</td>')
        for m in METHODS:
            print(f'<td>{g[m][field]:.{digits}f}</td>')
        print(f'<td>{g["paced"]["end_pct"]-g[baseline]["end_pct"]:+.3f}</td></tr>')
    print('</table></div></details>')


def render(runs, traces):
    print('''<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>潮汐 RC.14 · 下限保护与升流步幅</title>
<style>body{max-width:1000px;margin:auto;padding:16px;color:#183347;font:16px/1.65 system-ui}
h1{font-size:1.48em}h2{font-size:1.18em;margin-top:1.8em}small,summary{color:#006e78}
summary{cursor:pointer;padding:8px 0}div{overflow:auto;margin:12px 0}table{border-collapse:collapse;
font-size:14px;white-space:nowrap;width:100%}th,td{padding:8px;text-align:right;border-bottom:1px solid #dce6eb}
th,tr:last-child{background:#e8f6f2}th:first-child,td:first-child{text-align:left;background:#eef5fa;position:sticky;left:0}
details td:first-child{position:static}svg{display:block;max-width:720px;width:100%;margin:auto;fill:#183347;font-size:15px}
aside{background:#e8f6f2;border-left:4px solid #006e78;padding:12px}</style>
<small>ChargePilot-tide / RC.14 · 纯离线仿真，不是实机测量或配置</small>
<h1>为什么只差 150 mA，却降不到下限？</h1>
<p>温控观察器通常忽略不足 200 mA 的小幅降流。如果目标恰好是 1.15 A，就可能无法再降至 1 A。
这次只在息屏非游戏、连续观测就绪时补上这一步，再分别检查升流防抖和步幅限制的代价。</p>''')
    idle = [(k, g) for k, g in runs.items() if k[0] not in ('game', 'stress')]
    base, new = ([g[m] for _, g in idle] for m in PAIR)
    change = 100*(sum(r['over_s'] for r in new)/sum(r['over_s'] for r in base)-1)
    delta = mean(r['end_pct'] for r in new)-mean(r['end_pct'] for r in base)
    print(f'<aside>合计 {len(idle)} 组息屏，相比 RC.13，RC.14 累计超墙时间 <b>{change:+.2f}%</b>，'
          f'两小时末电量平均 <b>{delta:+.2f} 个百分点</b>。仍有 {sum(r["over_s"] > 0 for r in new)} 组超过 43°C。</aside>')
    print('''<p>模拟从 15% 起充，按 0.1 秒积分统计电芯严格高于温墙的时间。表格可横滑，时长增加和峰温升高按相对 RC.13 的组数统计。
RC.12 与 RC.13 分别取提前收紧版和余热＋等待版；其后三行在 RC.13 上依次叠加下限保护、非对称防抖、自适应升流步幅。</p>''')
    for key, title, end in [(inertia.COUNTER, '下限反例 · 不等间隔负载，无断采', 1500),
                            (inertia.CASE, '延迟升温反例 · 连续四次断采', 2250)]:
        print(f'<h2>{title}</h2><small>{" / ".join(key)}</small>')
        if traces:
            print('<p><b style="color:#a55407">— RC.13</b>　<b style="color:#006e78">— RC.14</b>　红虚线：43°C</p>')
            inertia.chart(traces, key, end, PAIR)
            print('<small>局部放大，温度每 3 秒绘一点，目标电流保留全部变化。下表统计整段两小时。</small>')
        table([runs[key]])
    print('<h2>旧反例逐项复查</h2><p>选取 RC.13 比 RC.12 超墙时间长的原工况，属于开发集的子集，不重复计入汇总。'
          '工况为负载 / 热容 J/K / 内阻 mΩ / 滞后秒数 / 时钟。明细末电量变化为 RC.14 减去对应对照。</p>')
    details('旧反例超墙秒数，末电量对照 RC.13', regressions(runs))
    for title, scenes in [('冻结参数后验证 · 错峰升温与脉冲，43°C', ('holdout',)),
                          ('原息屏 · 恒定、脉冲和渐变，43°C', inertia.PROFILES[:3]),
                          ('双脉冲 · 八轮，43°C', ('train',)), ('不等间隔突变，43°C', ('irregular',)),
                          ('游戏与压力 · 不启用新逻辑，40°C', inertia.PROFILES[3:])]:
        print(f'<h2>{title}</h2>')
        table([g for k, g in runs.items() if k[0] in scenes])
    print('<h2>还需关注的工况</h2>')
    details('峰温升高，°C，末电量对照 RC.13', [(k, g) for k, g in idle
            if g['paced']['peak_C'] > g['combined']['peak_C']], field='peak_C')
    details('加步幅限制后超墙更久，秒，末电量对照防抖版', [(k, g) for k, g in idle
            if g['paced']['over_s'] > g['hysteresis']['over_s']], baseline='hysteresis')
    print('<p>首点升流只计断采恢复时的正目标上调，不计从停充恢复。所有工况使用同一热模型，未覆盖真实设备偏差或厂商保护，不能据此接管充电。</p></html>')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--trace', type=argparse.FileType('r'))
    args = parser.parse_args()
    runs = collect(sys.stdin)
    render(runs, inertia.read_traces(args.trace, runs, PAIR) if args.trace else None)
