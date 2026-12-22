"""Validate RC.18, keeping the thermal and charge-recovery experiments separate."""
import argparse
import sys
from itertools import product
from math import ceil, floor
from statistics import mean

import thermal_inertia as inertia
import thermal_margin as margin
import thermal_settle as settle

METHODS = dict(combined='RC.13', recheck='RC.16', settled='RC.17', anchor_only='只限回升',
               full_cut='再加缓恢复', brake='再加回温保护', refill='再加电量补偿')
TRACED = tuple(METHODS)[1:]
LATE_FAIL = (*settle.LATE_RAMP[:4], 'late_fail', 'wander')
LONG = ('pulse', '135', '44', '85', 'long_fail', 'wander')
MIXED = ('ramp', '100', '27', '72', 'check_mixed', 'low')
FRESH_FAIL = ('ramp', '97', '45', '41', 'return_fail', 'wander')
FRESH_STALL = (*FRESH_FAIL[:4], 'return_stall', 'wander')
LONG_STALL = ('ramp', '110', '42', '12', 'long_stall', 'normal')
WORST = ('ramp', '135', '30', '33', 'long_fail', 'wander_noise')
MISSED = ('pulse', '102', '43', '37', 'late_fail', 'wander')
ADDED = ('pulse', '97', '32', '41', 'return_fail', 'wander_noise')
CASES = (settle.STEADY, margin.STALL, margin.EDGE, settle.PULSE_LOW, settle.STAGGERED,
         settle.LATE_RAMP, LATE_FAIL, settle.LOW, LONG, FRESH_FAIL, FRESH_STALL,
         LONG_STALL, WORST, MISSED, ADDED)
OUTAGES = ((131, 135), (264, 270), (719, 728), (1615, 1625), (2565, 2578), (3494, 3499),
           (5568, 5576), (6501, 6512))
LONG_GAPS = ((70, 130), (320, 440))
WINDOWS = dict(settle.WINDOWS, long_fail=LONG_GAPS, long_stall=LONG_GAPS, return_fail=OUTAGES, return_stall=OUTAGES)
GAPS = dict(settle.GAPS, return_fail=len(OUTAGES), return_stall=len(OUTAGES))


def validation():
    return product(('steady', 'pulse', 'ramp', 'holdout'), ('97', '128'), ('32', '45'), ('41', '77'),
                   ('return_fail', 'return_stall'), margin.FRESH)


def grid():
    yield from settle.grid()
    yield from validation()


def collect(stream, scenarios=grid):
    return inertia.collect(stream, METHODS, scenarios, sensor=True, gaps=GAPS)


def read_trace(stream, runs):
    return margin.read_trace(stream, runs, methods=TRACED, cases=CASES, outages=WINDOWS)


def pairs(cases, base='settled', candidate='brake'):
    return [(g[base], g[candidate]) for g in cases.values()]


def changes(rows):
    shorter = sum(b['over_s'] < a['over_s'] for a, b in rows)
    longer = sum(b['over_s'] > a['over_s'] for a, b in rows)
    added = sum(b['over_s'] > 0 == a['over_s'] for a, b in rows)
    return shorter, longer, added


def delta(rows, field):
    return mean(b[field]-a[field] for a, b in rows)


def headline(cases, title):
    rows = pairs(cases)
    shorter, longer, added = changes(rows)
    a, b = (sum(row[i]['over_s'] for row in rows) for i in (0, 1))
    pct = f'（{100*(b/a-1):+.2f}%）' if a else ''
    print(f'<section><strong>{title} · {len(cases):,} 组</strong><br>'
          f'超墙总时长 {a:,.1f} → <b>{b:,.1f} 秒</b>{pct}<br>'
          f'{shorter} 组缩短，{longer} 组延长，其中 <b>{added} 组新增</b>。'
          f'平均末电量变化 {delta(rows, "end_pct"):+.4f} 个百分点。</section>')


def breakdown(cases, column, labels):
    print('<div><table><tr><th>分组</th><th>组数</th><th>RC.17 秒</th><th>回温保护秒</th>'
          '<th>缩短 / 延长 / 其中新增</th><th>末电量差（百分点）</th><th>峰温升高</th></tr>')
    for value, label in labels.items():
        rows = pairs({k: g for k, g in cases.items() if k[column] == value})
        shorter, longer, added = changes(rows)
        print(f'<tr><td>{label}</td><td>{len(rows)}</td><td>{sum(a["over_s"] for a, _ in rows):,.1f}</td>'
              f'<td>{sum(b["over_s"] for _, b in rows):,.1f}</td><td>{shorter} / {longer} / {added}</td>'
              f'<td>{delta(rows, "end_pct"):+.4f}</td><td>{sum(b["peak_C"] > a["peak_C"] for a, b in rows)}</td></tr>')
    print('</table></div>')


def compare(cases):
    margin.table(cases.values(), METHODS, 'settled')
    for base in ('settled', 'recheck', 'full_cut'):
        margin.details(cases, base, candidate='brake', title='回温保护版', methods=METHODS)
    rows = pairs(cases, 'brake', 'refill')
    shorter, longer, added = changes(rows)
    changed = sum(a['end_pct'] != b['end_pct'] for a, b in rows)
    print(f'<p>单看电量补偿：{changed} 组末电量改变，平均变化 {delta(rows, "end_pct"):+.4f} 个百分点。'
          f'超墙 {shorter} 组缩短、{longer} 组延长，其中 {added} 组新增。</p>')
    margin.details(cases, 'brake', candidate='refill', title='电量补偿版', methods=METHODS)


def ticks(values, unit, center=None):
    lo, hi = floor(min(values)/unit), ceil(max(values)/unit)
    step = max(1, ceil((hi-lo)/5))
    if center is not None and lo <= center/unit <= hi:
        lo -= (lo-round(center/unit)) % step
    return [round(v*unit, 3) for v in range(lo, max(lo+1, hi)+step, step)]


def example(runs, traces, key, title, start, end, base='settled', candidate='brake'):
    print(f'<h3>{title}</h3><small>{" / ".join(key)}</small>')
    old, new = runs[key][base], runs[key][candidate]
    print(f'<p>{METHODS[base]} → {METHODS[candidate]}，两小时超墙 {old["over_s"]:.1f} → <b>{new["over_s"]:.1f} 秒</b>；'
          f'峰温 {old["peak_C"]:.5f} → {new["peak_C"]:.5f}°C；'
          f'末电量 {old["end_pct"]:.3f}% → {new["end_pct"]:.3f}%；'
          f'目标变更 {old["edits"]} → {new["edits"]} 次。</p>')
    if traces:
        a, b = traces[key, base], traces[key, candidate]
        t = next((i for i, (x, y) in enumerate(zip(a, b)) if x[2] != y[2]), None)
        if t is not None:
            print(f'<p>首次目标分歧在第 {t} 秒：{a[t][2]} → {b[t][2]} mA。</p>')
        else:
            print('<p>两版全程目标相同。</p>')
        visible = a[start:end+1] + b[start:end+1]
        temps = ticks([p[0] for p in visible], 0.05, 43)
        amps = ticks([p[2]/1000 for p in visible], 0.1)
        margin.chart(traces, key, start, end, temps, amps, outages=WINDOWS,
                     comparison=(base, METHODS[base], candidate, METHODS[candidate]))
    print('<details><summary>查看七种策略的两小时指标</summary>')
    margin.table([runs[key]], METHODS, 'settled')
    print('</details>')


def render(runs, traces):
    history = {k: runs[k] for k in settle.grid() if k[0] not in ('game', 'stress')}
    normal = {k: g for k, g in history.items() if k[-1] == 'normal'}
    steady = {k: g for k, g in normal.items() if k[0] == 'steady'}
    fresh = {k: runs[k] for k in validation()}
    print('''<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>潮汐 RC.18 · 回升与二次升温</title>
<style>
body{max-width:940px;margin:auto;padding:18px;color:#153649;font:16px/1.65 system-ui;font-variant-numeric:tabular-nums}
h1{font-size:1.55em;line-height:1.3}h2{font-size:1.3em;margin-top:1.9em;border-top:2px solid #c4d9dd;padding-top:.7em}
h3{font-size:1.08em;margin:1.5em 0 .2em}small,summary,a{color:#00686b}a{display:inline-block;margin:0 14px 6px 0}
header{border-top:5px solid #00746d;padding-top:10px}aside{background:#fff4e6;border-left:4px solid #b45813;padding:12px}
section{background:#e9f7f4;padding:12px;border-radius:10px;margin:12px 0}summary{cursor:pointer;padding:6px 0}
div{overflow:auto;margin:12px 0}table{font-size:14px;white-space:nowrap;border-collapse:collapse;width:100%}
th,td{text-align:right;padding:8px;border-bottom:1px solid #d6e3e9}th{background:#e4f5f1}
th:first-child,td:first-child{position:sticky;left:0;text-align:left;background:#eef5fa}details td:first-child{position:static}
svg{display:block;max-width:720px;width:100%;margin:auto;fill:#163448;font-size:15px}
</style></head><body><header><small>ChargePilot-tide / RC.18 · 本地合成实验，不是安装包或实测</small>
<h1>回升后又开始升温，什么时候该降流？</h1>
<a href="#curves">逐秒曲线</a><a href="#risks">退步工况</a><a href="#validation">新参数验证</a><a href="#history">历史回测</a><a href="#charge">电量代价</a></header>
<p>主对照：RC.17 → RC.18 回温保护。超墙按模型电芯严格高于 43°C 的时间统计，每 0.1 秒判断一次。
每组从 15% 开始充电两小时，末电量是充入量的对照指标，不是能量转换效率。</p>''')
    headline(fresh, '冻结后新参数')
    headline(history, '历史息屏回测')
    loss = delta(pairs(normal, 'brake', 'combined'), 'end_pct')
    print(f'<aside>原 600 组平均末电量比 RC.13 低 {loss:.4f} 个百分点，损失 ≤1 个百分点的目标'
          f'{"未达成" if loss > 1 else "已达成"}。两组旧反例不再超墙，不代表其他工况不退步。'
          '单个温度读数无法校准自身误差，不能据此启用实机控制。</aside>')
    print('''<h2>拆开比较四个变化</h2>
<p>前三种基准策略为 RC.13、RC.16、RC.17。新策略从 RC.16 开始逐步叠加，第四步只用于评估充电速度。</p>
<ol><li>只限回升：再次跨过同一温度刻度仍完整降流。原来的均方根限幅只限制后续升流。</li>
<li>再加缓恢复：恢复 RC.17 高温下限标记，不再减免重复降幅。</li>
<li>再加回温保护：到过下限且距墙不超过 1.5°C，升流后出现持续单格回温且余量不足时，提前执行原降流。
降温趋势变平时，升流后至少等 60 秒才可再次升流，原规则更严时从严。断采会重建观察窗口。</li>
<li>再加电量补偿：不在上述观察期时，连续 40 个读数均距墙至少 0.9°C，温度趋势不升、实测跟随、无明显噪声和外热等条件满足，才尝试放宽低流回升步幅和升后间隔。不能突破上游建议或限幅。</li></ol>
<p>表格可横滑。七策略表中，超墙时长增加和峰温升高均与 RC.17 逐组比较；新增指对照未超墙、候选超墙。退步清单另列不同对照。
工况键依次为负载 / 热容 J/K / 内阻 mΩ / 传感器时间常数 s / 采样时序 / 读数扰动。</p>
<h2 id="curves">逐秒诊断</h2>''')
    if traces:
        print('<p>局部曲线不一定包含整段峰值。阶梯线是目标电流，紫色区域是中断；曲线重合时绿色覆盖橙色。</p>')
    example(runs, traces, settle.LATE_RAMP, '卡顿前的最后一次降流机会', 3550, 4150, 'full_cut')
    if traces:
        a, b = (traces[settle.LATE_RAMP, m] for m in ('full_cut', 'brake'))
        print(f'<p>第 3683 秒读到 {b[3683][1]:.1f}°C，回温保护从 {b[3682][2]} 降至 {b[3683][2]} mA。'
              f'第 3688–3694 秒没有调度，各自保持目标。到第 4069 秒电流目标都已降到底，模型电芯仍为 '
              f'{a[4069][0]:.5f} / {b[4069][0]:.5f}°C。与 RC.16 相比，整段超墙仍多 '
              f'{runs[settle.LATE_RAMP]["brake"]["over_s"]-runs[settle.LATE_RAMP]["recheck"]["over_s"]:.1f} 秒。</p>')
    example(runs, traces, LATE_FAIL, '同一中断时段，改为读取失败', 3550, 4150, 'full_cut')
    example(runs, traces, settle.PULSE_LOW, '上轮新增 · 脉冲负载与固定偏低', 1700, 2150)
    example(runs, traces, settle.STAGGERED, '上轮新增 · 错峰负载与缓变偏低', 1400, 1900)
    if traces:
        for key, sec in ((settle.PULSE_LOW, 5635), (settle.STAGGERED, 7040)):
            a, b = (traces[key, m][sec] for m in ('settled', 'brake'))
            print(f'<p>{key[0]} 第 {sec} 秒：两版目标均为 {b[2]} mA，模型电芯 {a[0]:.5f} → {b[0]:.5f}°C。'
                  '整段差异不能只归因于第一次降流。</p>')
    example(runs, traces, margin.EDGE, '缓慢少报 · 保留旧版改善', 2750, 3950, 'recheck')
    example(runs, traces, settle.LOW, '固定少报 0.3°C · 仍然超墙', 3250, 4000)
    print('<details><summary>展开两组未超墙的断采复查</summary>')
    example(runs, traces, margin.STALL, '7 秒卡顿 · 维持提前保护', 120, 420, 'recheck')
    if traces:
        pts = traces[margin.STALL, 'brake']
        print(f'<p>第 165 秒首道保护时限为 {pts[165][3]} 秒，调度卡顿期间不能执行降流。'
              f'第 173 秒醒来时降至 {pts[173][2]} mA。</p>')
    example(runs, traces, LONG, '长时间读取失败 · 升流间隔不再统一延长', 1550, 2300)
    print('</details>')
    print('<h3>混合中断 · 不等间隔采样，不补成逐秒曲线</h3>')
    print(f'<small>{" / ".join(MIXED)}</small>')
    margin.table([runs[MIXED]], METHODS, 'settled')
    print('''<h2 id="risks">为什么暂不采用？</h2><p>以下四组在全量结果出来后补录，不参与调参。
反例既包括原本不超墙的工况，也包括峰温下降但超墙时间延长的工况。</p>''')
    example(runs, traces, ADDED, '新验证唯一新增 · 脉冲负载与缓变偏低叠加抖动', 3000, 4050)
    if traces:
        a, b = (traces[ADDED, m] for m in ('settled', 'brake'))
        print(f'<p>第 1088 秒候选没有跟着升流，但到第 3331 秒，电芯已从对照的 {a[3331][0]:.3f}°C '
              f'变为 {b[3331][0]:.3f}°C。到第 3837 秒，两者目标都在下限，电芯分别为 '
              f'{a[3837][0]:.5f} 和 {b[3837][0]:.5f}°C。没有调高温墙或放宽上游目标。</p>')
    example(runs, traces, WORST, '历史延长最多 · 长时间读取失败', 800, 2650)
    example(runs, traces, MISSED, '历史新增 · 分步看完整降流和回温保护', 3100, 4150)
    print(f'<p>只保留完整降流与缓恢复时已经超墙 {runs[MISSED]["full_cut"]["over_s"]:.1f} 秒，'
          '不能把新增全部归因于回温保护。</p>')
    example(runs, traces, LONG_STALL, '原 600 组延长最多 · 峰温更低，超墙却更久', 5200, 6300)
    print('''<h2 id="validation">新参数验证 · 256 组</h2><p>四种负载，热容 97/128 J/K，内阻 32/45 mΩ，
滞后 41/77 秒，四种读数条件。八个相同时间窗口分别模拟失败和卡顿。仅为同一模型的新参数，不是独立机型验证。
各维度表格拆分同一批数据，不能重复加总。</p>''')
    compare(fresh)
    guard = pairs(fresh, 'brake', 'refill')
    total = sum(a['over_s'] for a, _ in guard)
    extra = sum(b['over_s'] for _, b in guard)-total
    pct = f'（{100*extra/total:+.2f}%）' if total else ''
    print(f'<aside>在新参数下，电量补偿相对回温保护让累计超墙时长变化 {extra:+.1f} 秒{pct}，'
          f'{sum(b["peak_C"] > a["peak_C"] for a, b in guard)} 组峰温升高。本轮不采用补偿。</aside>')
    breakdown(fresh, -1, margin.FRESH)
    breakdown(fresh, 4, dict(return_fail='读取失败', return_stall='调度卡顿'))
    example(runs, traces, FRESH_FAIL, '预选新工况 · 读取失败', 3050, 4500)
    example(runs, traces, FRESH_STALL, '预选新工况 · 调度卡顿', 3050, 4500)
    print('<h2 id="history">历史息屏回测 · 原 600 组</h2>')
    compare(normal)
    breakdown(normal, 0, dict(steady='恒定', pulse='脉冲', ramp='渐变', train='双脉冲', irregular='不等间隔', holdout='错峰'))
    print('<h2>历史息屏回测 · 其余 1,792 组</h2><p>含 RC.17 的 256 组验证，本轮只算历史。</p>')
    compare({k: g for k, g in history.items() if k not in normal})
    print('<h2 id="charge">电量代价 · 原 600 组中的恒定负载 108 组</h2>')
    margin.table(steady.values(), METHODS, 'settled')
    example(runs, traces, settle.STEADY, '只看补偿一步 · 调档、峰温和充入量', 600, 2700, 'brake', 'refill')
    print(f'<p>共 {len(runs):,} 组 × {len(METHODS)} 种策略。216 组游戏与压力使用 40°C 温墙，各策略指标一致，'
          f'不计入息屏统计。每种策略 {sum(g["brake"]["resumes"] for g in runs.values()):,} 次断采恢复，'
          '正目标首点升流为 0。策略看不到真温、热参数、注入误差或未来负载。无实机写入。</p></body></html>')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--trace', type=argparse.FileType('r'))
    args = parser.parse_args()
    runs = collect(sys.stdin)
    render(runs, read_trace(args.trace, runs) if args.trace else None)
