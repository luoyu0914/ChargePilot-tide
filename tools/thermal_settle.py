"""Validate RC.17 paired results and render a standalone offline report."""
import argparse
import sys
from itertools import product
from statistics import mean

import thermal_inertia as inertia
import thermal_margin as margin

METHODS = dict(combined='RC.13', recheck='RC.16 复查', quiet='单格防抖',
               equilibrium='再加稳态限幅', settled='再加高温缓恢复')
TRACED = tuple(METHODS)[1:]
STEADY = ('steady', '110', '42', '12', 'regular', 'normal')
LOW = ('pulse', '98', '29', '45', 'edge_stall', 'low')
RAMP = ('ramp', '98', '29', '45', 'edge_stall', 'clean')
FRESH = ('pulse', '102', '31', '81', 'late_fail', 'wander')
PULSE_LOW = ('pulse', '105', '30', '33', 'regular', 'low')
STAGGERED = ('holdout', '135', '30', '33', 'shift_stall', 'wander')
LATE_RAMP = ('ramp', '102', '43', '37', 'late_stall', 'wander')
CASES = (STEADY, margin.STALL, margin.EDGE, LOW, RAMP, FRESH, PULSE_LOW, STAGGERED, LATE_RAMP)
LATE = ((107, 113), (272, 277), (596, 605), (1410, 1421), (2418, 2422), (3688, 3695), (5411, 5421))
WINDOWS = dict(margin.WINDOWS, late_fail=LATE, late_stall=LATE)
GAPS = dict(inertia.GAPS, **{clock: len(gaps) for clock, gaps in WINDOWS.items()})


def validation():
    return product(('steady', 'pulse', 'ramp', 'irregular'), ('102', '132'), ('31', '43'), ('37', '81'),
                   ('late_fail', 'late_stall'), margin.FRESH)


def grid():
    yield from margin.grid()
    yield from validation()


def collect(stream, scenarios=grid):
    return inertia.collect(stream, METHODS, scenarios, sensor=True, gaps=GAPS)


def read_trace(stream, runs):
    return margin.read_trace(stream, runs, methods=TRACED, cases=CASES, outages=WINDOWS)


def compare(cases):
    margin.table(cases.values(), METHODS, 'recheck')
    new = [(k, g) for k, g in cases.items() if g['settled']['over_s'] > 0 == g['recheck']['over_s']]
    if new:
        print('<p>新增超墙逐步对照 · 前两列峰温单位为 °C，后三列为超墙秒数。</p>'
              '<div><table><tr><th>工况</th><th>RC.16 峰温</th><th>缓恢复峰温</th>'
              '<th>单格防抖</th><th>再加稳态限幅</th><th>再加高温缓恢复</th></tr>')
        for key, g in new:
            print(f'<tr><td>{" / ".join(key)}</td><td>{g["recheck"]["peak_C"]:.5f}</td>'
                  f'<td>{g["settled"]["peak_C"]:.5f}</td><td>{g["quiet"]["over_s"]:.1f}</td>'
                  f'<td>{g["equilibrium"]["over_s"]:.1f}</td><td>{g["settled"]["over_s"]:.1f}</td></tr>')
        print('</table></div>')
    margin.details(cases, 'recheck', candidate='settled', title='缓恢复版', methods=METHODS)


def breakdown(cases, index, labels):
    print('<div><table><tr><th>工况</th><th>组数</th><th>RC.16 超墙秒</th><th>缓恢复超墙秒</th>'
          '<th>末电量差（百分点）</th><th>目标变更差</th><th>超墙更久 / 新增</th></tr>')
    for key, label in labels.items():
        pairs = [(g['recheck'], g['settled']) for k, g in cases.items() if k[index] == key]
        worse = [a for a, b in pairs if b['over_s'] > a['over_s']]
        print(f'<tr><td>{label}</td><td>{len(pairs)}</td><td>{sum(a["over_s"] for a, _ in pairs):,.1f}</td>'
              f'<td>{sum(b["over_s"] for _, b in pairs):,.1f}</td>'
              f'<td>{mean(b["end_pct"]-a["end_pct"] for a, b in pairs):+.4f}</td>'
              f'<td>{sum(b["edits"]-a["edits"] for a, b in pairs):+,}</td>'
              f'<td>{len(worse)} / {sum(not a["over_s"] for a in worse)}</td></tr>')
    print('</table></div>')


def example(runs, traces, key, title, start, end, temp, current):
    print(f'<h2>{title}</h2><small>{" / ".join(key)}</small>')
    old, new = runs[key]['recheck'], runs[key]['settled']
    print(f'<p>两小时 · 超墙 {old["over_s"]:.1f} → <b>{new["over_s"]:.1f} 秒</b>，'
          f'变更 {old["edits"]} → <b>{new["edits"]} 次</b>，'
          f'末电量 {old["end_pct"]:.3f}% → <b>{new["end_pct"]:.3f}%</b>，'
          f'峰温 {old["peak_C"]:.5f} → <b>{new["peak_C"]:.5f}°C</b>。</p>')
    if traces:
        before, after = (traces[key, m] for m in ('recheck', 'settled'))
        t = next((i for i, (a, b) in enumerate(zip(before, after)) if a[2] != b[2]), None)
        if t is None:
            print('<p>两版全程目标相同。</p>')
        else:
            print(f'<p>首次目标分歧：第 {t} 秒，{before[t][2]} → {after[t][2]} mA。</p>')
        margin.chart(traces, key, start, end, temp, current, outages=WINDOWS,
                     comparison=('recheck', METHODS['recheck'], 'settled', 'RC.17 缓恢复'))
    print('<details><summary>查看该工况五种策略的完整指标</summary>')
    margin.table([runs[key]], METHODS, 'recheck')
    print('</details>')


def render(runs, traces):
    dev = {k: runs[k] for k in margin.grid() if k[0] not in ('game', 'stress')}
    normal = {k: g for k, g in dev.items() if k[-1] == 'normal'}
    steady = [g for k, g in normal.items() if k[0] == 'steady']
    fresh = {k: runs[k] for k in validation()}
    loss = mean(g['combined']['end_pct']-g['settled']['end_pct'] for g in normal.values())
    print('''<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>潮汐 RC.17 · 稳态限幅与高温恢复</title>
<style>
body{max-width:960px;margin:auto;padding:18px;color:#163448;font:16px/1.65 system-ui;font-variant-numeric:tabular-nums}
h1{font-size:1.55em;line-height:1.3}h2{font-size:1.18em;margin-top:1.8em}small,summary,a{color:#00686b}
header{border-top:5px solid #00746d;padding-top:10px}aside{background:#fff4e6;border-left:4px solid #b45813;padding:12px}
section{background:#e9f7f4;padding:12px;border-radius:10px;margin:12px 0}summary{cursor:pointer;padding:6px 0}
div{overflow:auto;margin:12px 0}table{font-size:14px;white-space:nowrap;border-collapse:collapse;width:100%}
th,td{text-align:right;padding:8px;border-bottom:1px solid #d6e3e9}th,tr:last-child{background:#e4f5f1}
th:first-child,td:first-child{position:sticky;left:0;text-align:left;background:#eef5fa}details td:first-child{position:static}
svg{display:block;max-width:720px;width:100%;margin:auto;fill:#163448;font-size:15px}
</style></head><body><header><small>ChargePilot-tide / RC.17 · 离线实验，不是安装包或实测</small>
<h1>温度只跳了 0.1°C，需要每次降 350 mA 吗？</h1>
<a href="#curves">对照曲线</a>　<a href="#fresh">新参数验证</a>　<a href="#dev">历史回测</a>　<a href="#risks">退步工况</a></header>''')
    a, b = (sum(g[m]['edits'] for g in steady) for m in ('recheck', 'settled'))
    delta = mean(g['settled']['end_pct']-g['recheck']['end_pct'] for g in steady)
    print(f'<section>原恒定负载 {len(steady)} 组 · 目标变更共 <b>{a:,} → {b:,} 次</b>（{100*(b/a-1):+.1f}%），'
          f'平均末电量变化 <b>{delta:+.4f} 个百分点</b>。以 RC.16 复查版为对照。</section>')
    worse = [g for g in fresh.values() if g['settled']['over_s'] > g['recheck']['over_s']]
    added = sum(g['settled']['over_s'] > 0 == g['recheck']['over_s'] for g in dev.values())
    print(f'<aside>历史息屏回测新增超墙 <b>{added} 组</b>。新验证 {len(fresh)} 组中，缓恢复版有 <b>{len(worse)} 组</b>超墙更久，'
          f'其中新增 <b>{sum(not g["recheck"]["over_s"] for g in worse)} 组</b>。'
          f'原 600 组息屏末电量比 RC.13 低 {loss:.4f} 个百分点，损失 ≤1 个百分点的目标'
          f'{"未达到" if loss > 1 else "已达到"}。不能据此启用实机控制。</aside>')
    print('''<p>从 15% 起充两小时。按模型电芯真温严格高于 43°C 的时间统计，每 0.1 秒判断一次。
策略看不到真温、读数偏差、热参数或未来负载。所有结果都是同一热模型下的合成数据。</p>
<ol><li>单格防抖：首次照常保护。连续采样期间，间隔至少 240 秒、同一刻度与相近电流再次触发，
且中间未离开这两格、短窗只有一次上跳、长期温漂小、无外热等条件都满足，才把额外降流减至 100 mA。</li>
<li>再加稳态限幅：结合 120 秒指数均方根电流限制回升。连续 40 个读数比触发点低至少 0.2°C 才解除。
这个上限不是测出的长期安全电流。</li>
<li>再加高温缓恢复：在电流下限且距墙 ≤0.3°C 时，暂停单格减免和低电流加速，
升流每次最多 200 mA、升后至少等 120 秒。连续 40 点距墙 ≥1.6°C 才解除。断采会重建历史。</li></ol>
<p id="curves">曲线为局部逐秒对照，阶梯线是目标而非实测电流；紫色为中断，重合处绿色覆盖橙色。
工况依次为负载 / 热容 J/K / 内阻 mΩ / 传感器时间常数 s / 采样时序 / 读数扰动。</p>''')
    example(runs, traces, STEADY, '恒定负载 · 首次收紧，重复时限幅', 600, 3000,
            (42, 42.1, 42.2, 42.3), (1.2, 1.4, 1.6, 1.8, 2))
    if traces:
        old, new = (traces[STEADY, m] for m in ('recheck', 'settled'))
        print(f'<p>第 771 秒两者均降到 {new[771][2]} mA。第 1241 秒再次触发时，'
              f'分别降至 {old[1241][2]} 和 {new[1241][2]} mA。少改目标不等于更凉，需同时看峰温。</p>')
    example(runs, traces, margin.EDGE, '读数缓慢偏低 · 失联很久之后才超墙', 2500, 3950,
            (41.5, 42, 42.5, 43, 43.2), (0, 1, 2, 3))
    if traces:
        old, new = (traces[margin.EDGE, m] for m in ('recheck', 'settled'))
        print(f'<p>第 3840 秒：'
              f'传感器 {old[3840][1]:.1f} → {new[3840][1]:.1f}°C，'
              f'模型电芯 {old[3840][0]:.3f} → {new[3840][0]:.3f}°C。单个传感器不能校准自身偏差。</p>')
    example(runs, traces, LOW, '固定偏低 0.3°C · 卡顿后仍会超墙', 3250, 4000,
            (42, 42.5, 43, 43.2), (0, 1, 2, 3))
    example(runs, traces, RAMP, '渐增负载 · 长时间积热', 1800, 3000,
            (41, 42, 43, 44), (0, 1, 2, 3))
    example(runs, traces, margin.STALL, '7 秒卡顿 · 保留提前保护', 120, 420,
            (42, 42.5, 43, 43.2), (0, 2, 4, 6, 8, 10))
    if traces:
        pts = traces[margin.STALL, 'settled']
        print(f'<p>第 165 秒首次保护时限 {pts[165][3]} 秒，'
              f'第 166–172 秒无调度，醒来第 173 秒目标为 {pts[173][2]} mA。卡顿期间不能执行保护。</p>')
    print('''<h2 id="fresh">新参数验证 · 256 组</h2>
<p>冻结后新增四种负载、两组热容、两组内阻、两组滞后，成对施加七次读数失败或调度卡顿，
配合四种读数条件。不同表格按维度拆分同一批工况，不能再相加。</p>
<p>表格可横滑。时长增加、峰温升高均按同组与 RC.16 比较；新增指此前未超墙、现在超墙。目标变更列为总次数。</p>''')
    compare(fresh)
    breakdown(fresh, -1, margin.FRESH)
    breakdown(fresh, 4, dict(late_fail='读取失败', late_stall='调度卡顿'))
    example(runs, traces, FRESH, '预选新工况 · 脉冲负载与缓变偏差', 6100, 7100,
            (41.9, 42, 42.2, 42.4), (1, 1.25, 1.5, 1.75, 2))
    print('<h2 id="dev">历史回测 · 原 600 组息屏</h2><p>只在此表核对与 RC.13 相比的末电量目标。</p>')
    compare(normal)
    breakdown(normal, 0, dict(steady='恒定', pulse='脉冲', ramp='渐变', train='双脉冲', irregular='不等间隔', holdout='错峰'))
    print('<h2>历史回测 · 其余 1536 组息屏</h2><p>包含 RC.15 及 RC.16 的传感器与交叉验证矩阵，本轮均不算新验证。</p>')
    compare({k: g for k, g in dev.items() if k not in normal})
    print('''<h2 id="risks">退步工况 · 先看目标分歧，再看整段峰温</h2>
<p>这三组在汇总完成后选出，只补逐秒轨迹，没有据此调参。前两组是历史回测新增超墙的全部工况，
最后一组是新验证超墙时长增加最多的工况。局部曲线不一定包含整段最高点。</p>''')
    example(runs, traces, PULSE_LOW, '历史新增 · 脉冲负载与固定偏低', 1600, 2100,
            (42.2, 42.5, 42.8, 43), (0.8, 1.2, 1.6, 2, 2.4))
    example(runs, traces, STAGGERED, '历史新增 · 错峰负载与缓变偏低', 1400, 1800,
            (42.2, 42.4, 42.6, 42.8), (0.9, 1.1, 1.3, 1.5))
    if traces:
        for key, label in [(PULSE_LOW, '脉冲'), (STAGGERED, '错峰')]:
            old, new = (traces[key, m] for m in ('recheck', 'settled'))
            sec = max(range(len(new)), key=lambda t: new[t][0])
            print(f'<p>{label}负载：缓恢复版的逐秒电芯最高点在第 {sec} 秒，同一秒两版模型电芯分别为 '
                  f'{old[sec][0]:.5f} / {new[sec][0]:.5f}°C，目标 {old[sec][2]} / {new[sec][2]} mA。</p>')
    example(runs, traces, LATE_RAMP, '新验证 · 更慢回升也可能增加超墙时间', 3000, 4400,
            (42, 42.5, 43, 43.5), (0.8, 1.2, 1.6, 2, 2.4))
    if traces:
        old, new = (traces[LATE_RAMP, m] for m in ('recheck', 'settled'))
        print(f'<p>到第 3663 秒，两版目标变为 {old[3663][2]} 和 {new[3663][2]} mA。'
              '第一次少升流，不保证后续每次的目标都更低。第 3688–3694 秒调度卡顿，两版各自保持原目标。</p>')
    print(f'<p>共 {len(runs)} 组 × {len(METHODS)} 种策略。216 组游戏和压力使用 40°C 温墙，五种策略指标相同，不计入息屏均值。'
          f'每种策略 {sum(g["settled"]["resumes"] for g in runs.values()):,} 次恢复，正目标首点升流均为 0。'
          '没有实机写入。结果不代表设备故障率、实际充电速度或安全边界。</p></body></html>')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--trace', type=argparse.FileType('r'))
    args = parser.parse_args()
    runs = collect(sys.stdin)
    render(runs, read_trace(args.trace, runs) if args.trace else None)
