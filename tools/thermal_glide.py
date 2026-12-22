"""Compare RC.19 plateau detection, heat-limited steps and charge recovery offline."""
import argparse
import sys
from itertools import product
from statistics import mean

import thermal_inertia as inertia
import thermal_margin as margin
import thermal_return as prior
import thermal_settle as settle

METHODS = dict(combined='RC.13', full_cut='完整降流', pause_only='只加间隔', rise_only='只加提前降流',
               brake='RC.18', filtered='过滤抖动', glide='再限升幅', probe='过滤＋试升')
TRACED = tuple(METHODS)[1:]
FRESH = dict(clean='无额外误差', low='少报 0.3°C', wander='缓变偏低', wander_fresh='缓变偏低＋新抖动')
FAIL = ('pulse', '133', '33', '39', 'glide_fail', 'wander_fresh')
STALL = (*FAIL[:4], 'glide_stall', FAIL[-1])
BURST = ('pulse', '100', '27', '72', 'burst', 'low_noise')
ADDED = ('pulse', '105', '44', '33', 'shift_stall', 'wander_noise')
CASES = (settle.STEADY, margin.STALL, margin.EDGE, settle.LATE_RAMP, prior.LONG_STALL,
         prior.WORST, prior.MISSED, prior.ADDED, FAIL, STALL, BURST, ADDED)
OUTAGES = ((143, 148), (309, 318), (861, 865), (1834, 1845), (2268, 2275), (3613, 3623),
           (4814, 4820), (5927, 5939))
WINDOWS = dict(prior.WINDOWS, glide_fail=OUTAGES, glide_stall=OUTAGES,
               burst=((70, 75), (83, 86), (101, 109), (148, 150)))
GAPS = dict(prior.GAPS, glide_fail=len(OUTAGES), glide_stall=len(OUTAGES))


def validation():
    return product(('steady', 'pulse', 'ramp', 'holdout'), ('93', '133'), ('33', '47'), ('39', '79'),
                   ('glide_fail', 'glide_stall'), FRESH)


def grid():
    yield from prior.grid()
    yield from validation()


def collect(stream, scenarios=grid):
    return inertia.collect(stream, METHODS, scenarios, sensor=True, gaps=GAPS)


def read_trace(stream, runs):
    return margin.read_trace(stream, runs, methods=TRACED, cases=CASES, outages=WINDOWS, with_heat=True)


def cycles(points):
    """Four half-hour intervals. Charge and heat include time without a poll."""
    result = []
    for start in range(0, 7200, 1800):
        part = points[start:start+1800]
        changes = sum(points[i][2] != points[i-1][2] for i in range(max(1, start), start+1800))
        initial = points[start-1][6] if start else 15
        result.append((sum(p[4] for p in part)/1000, sum(p[5] for p in part), changes, part[-1][6]-initial))
    return result


def headline(cases, title):
    rows = prior.pairs(cases, 'brake', 'filtered')
    shorter, longer, added = prior.changes(rows)
    old, new = (sum(row[i]['over_s'] for row in rows) for i in (0, 1))
    pct = f'，{100*(new/old-1):+.4f}%' if old else ''
    cleared = sum(a['over_s'] > 0 == b['over_s'] for a, b in rows)
    print(f'<section><b>{title} · {len(rows):,} 组</b><br>超墙 {old:,.1f} → <strong>{new:,.1f} 秒</strong>'
          f'（{new-old:+,.1f} 秒{pct}）<br>'
          f'{shorter} 组缩短（{cleared} 组降到零），{longer} 组延长（<b>{added} 组新增</b>）。'
          f'{sum(b["peak_C"] > a["peak_C"] for a, b in rows)} 组峰温升高。'
          f'平均末电量变化 {prior.delta(rows, "end_pct"):+.4f} 个百分点。</section>')


def breakdown(cases, column, names):
    print('<div><table><tr><th>分组</th><th>组数</th><th>RC.18 秒</th><th>过滤后秒</th>'
          '<th>缩短 / 延长 / 其中新增</th><th>目标变更差</th><th>末电量差（百分点）</th></tr>')
    for value, label in names.items():
        rows = prior.pairs({k: g for k, g in cases.items() if k[column] == value}, 'brake', 'filtered')
        shorter, longer, added = prior.changes(rows)
        print(f'<tr><td>{label}</td><td>{len(rows)}</td><td>{sum(a["over_s"] for a, _ in rows):,.1f}</td>'
              f'<td>{sum(b["over_s"] for _, b in rows):,.1f}</td><td>{shorter} / {longer} / {added}</td>'
              f'<td>{sum(b["edits"]-a["edits"] for a, b in rows):+,}</td>'
              f'<td>{prior.delta(rows, "end_pct"):+.4f}</td></tr>')
    print('</table></div>')


def compare(cases):
    margin.table(cases.values(), METHODS, 'brake')
    print('<details><summary>分步对照：哪个变化带来改善或退步？</summary><div><table>'
          '<tr><th>对照 → 候选</th><th>超墙变化秒</th><th>缩短 / 延长 / 其中新增</th>'
          '<th>峰温升高</th><th>目标变更差</th><th>末电量差（百分点）</th></tr>')
    for base, candidate in (('full_cut', 'pause_only'), ('full_cut', 'rise_only'),
                            ('pause_only', 'brake'), ('rise_only', 'brake'),
                            ('brake', 'filtered'), ('full_cut', 'filtered'),
                            ('filtered', 'glide'), ('filtered', 'probe')):
        rows = prior.pairs(cases, base, candidate)
        shorter, longer, added = prior.changes(rows)
        print(f'<tr><td>{METHODS[base]} → {METHODS[candidate]}</td>'
              f'<td>{sum(b["over_s"]-a["over_s"] for a, b in rows):+,.1f}</td>'
              f'<td>{shorter} / {longer} / {added}</td><td>{sum(b["peak_C"] > a["peak_C"] for a, b in rows)}</td>'
              f'<td>{sum(b["edits"]-a["edits"] for a, b in rows):+,}</td>'
              f'<td>{prior.delta(rows, "end_pct"):+.4f}</td></tr>')
    print('</table></div></details>')
    for base, candidate in (('brake', 'filtered'), ('full_cut', 'filtered'),
                            ('filtered', 'glide'), ('filtered', 'probe')):
        margin.details(cases, base, candidate=candidate, title=METHODS[candidate], methods=METHODS)


def intervals(key, traces, base, candidate):
    series = [cycles(traces[key, method]) for method in (base, candidate)]
    if key in (prior.ADDED, ADDED, margin.EDGE):
        old, new = series
        delta = [b[1]-a[1] for a, b in zip(old, new)]
        print(f'<p>内阻发热变化：0–30 分钟 {delta[0]:+.2f} J，30–60 分钟 {delta[1]:+.2f} J，'
              f'两小时合计 {sum(delta):+.2f} J。</p>')
        if key == margin.EDGE:
            print('<p>限幅后两小时发热略少，但第二个半小时发热更多，下一轮负载脉冲仍然超墙。</p>')
    print('<details><summary>每 30 分钟的发热、超墙、调档和充入量</summary><div><table>'
          '<tr><th>分钟</th><th>策略</th><th>内阻发热 J</th><th>超墙秒</th><th>目标变更</th><th>充入（百分点）</th></tr>')
    for i, pair in enumerate(zip(*series)):
        for method, (over, heat, edits, charge) in zip((base, candidate), pair):
            print(f'<tr><td>{i*30}–{(i+1)*30}</td><td>{METHODS[method]}</td><td>{heat:.2f}</td>'
                  f'<td>{over:.1f}</td><td>{edits}</td><td>{charge:.4f}</td></tr>')
    print('</table></div></details>')


def noisy_cases(cases):
    noisy = [g for k, g in cases.items() if 'noise' in k[-1] or k[-1] == 'wander_fresh']
    changed = sum(g['filtered'] != g['brake'] for g in noisy)
    baseline = sum(g['filtered'] == g['full_cut'] == g['rise_only'] and g['brake'] == g['pause_only'] for g in noisy)
    print(f'<p>单看注入抖动的 {len(noisy)} 组，过滤后有 {changed} 组指标与 RC.18 不同，'
          f'{baseline} 组满足：过滤版、完整降流和只加提前降流的汇总指标相同，RC.18 与只加间隔相同。'
          '这是逐组比较，不是平均值。策略看不到注入的扰动类型。</p>')


def chart(traces, key, start, end, base='brake', candidate='filtered'):
    visible = traces[key, base][start:end+1]+traces[key, candidate][start:end+1]
    temps = prior.ticks([p[0] for p in visible], 0.05, 43)
    amps = prior.ticks([p[2]/1000 for p in visible], 0.1)
    margin.chart(traces, key, start, end, temps, amps, outages=WINDOWS,
                 comparison=(base, METHODS[base], candidate, METHODS[candidate]))


def example(runs, traces, key, title, start=None, end=None, base='brake', candidate='filtered'):
    print(f'<h3>{title}</h3><small>{" / ".join(key)}</small>')
    old, new = runs[key][base], runs[key][candidate]
    print(f'<p>{METHODS[base]} → {METHODS[candidate]}，两小时超墙 {old["over_s"]:.1f} → <b>{new["over_s"]:.1f} 秒</b>；'
          f'峰温 {old["peak_C"]:.5f} → {new["peak_C"]:.5f}°C；末电量 {old["end_pct"]:.3f}% → {new["end_pct"]:.3f}%；'
          f'目标变更 {old["edits"]} → {new["edits"]} 次。</p>')
    if traces:
        a, b = traces[key, base], traces[key, candidate]
        first = next((i for i, (p, q) in enumerate(zip(a, b)) if p[2] != q[2]), None)
        if first is None:
            print('<p>两版目标全程相同。</p>')
        else:
            print(f'<p>首次分歧在第 {first} 秒，目标 {a[first][2]} → {b[first][2]} mA。</p>')
        chart(traces, key, start, end, base, candidate)
        intervals(key, traces, base, candidate)
    print('<details><summary>八种策略的完整两小时指标</summary>')
    margin.table([runs[key]], METHODS, 'brake')
    print('</details>')


def chatter(traces):
    a, b = (traces[prior.ADDED, m] for m in ('brake', 'filtered'))
    window = [p[1] for p in a[1009:1049]]
    rises = sum(x < y for x, y in zip(window, window[1:]))
    falls = sum(x > y for x, y in zip(window, window[1:]))
    print(f'<p>第 1048 秒，前后两段 10 点均温差为 {mean(window[-10:])-mean(window[:10]):+.2f}°C，'
          f'但 40 点内有 {rises} 次上跳、{falls} 次下跳。两版都升到 {a[1048][2]} mA；'
          'RC.18 加了 60 秒等待，过滤版只保留原有保护。第 1088 秒两者才分开。</p>'
          f'<p>到第 3331 秒，过滤版电芯比 RC.18 低 {a[3331][0]-b[3331][0]:.5f}°C。'
          f'第 3837 秒，两者目标 {a[3837][2]} / {b[3837][2]} mA，电芯却是 '
          f'{a[3837][0]:.5f} / {b[3837][0]:.5f}°C。单次少升流不能保证之后一直更凉。</p>')


def render(runs, traces):
    history = {k: runs[k] for k in prior.grid() if k[0] not in ('game', 'stress')}
    normal = {k: g for k, g in history.items() if k[-1] == 'normal'}
    steady = {k: g for k, g in normal.items() if k[0] == 'steady'}
    fresh = {k: runs[k] for k in validation()}
    print('''<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>潮汐 RC.19 · 抖动与升流</title>
<style>
body{max-width:960px;margin:auto;padding:18px;color:#163648;font:16px/1.65 system-ui;font-variant-numeric:tabular-nums}
h1{font-size:1.6em;line-height:1.3}h2{font-size:1.3em;margin-top:2em;border-top:2px solid #c4d9dd;padding-top:.7em}
h3{font-size:1.1em;margin:1.6em 0 .2em}small,summary,a{color:#00686b}a{display:inline-block;margin:0 14px 6px 0}
header{border-top:5px solid #00746d;padding-top:10px}aside{background:#fff4e6;border-left:4px solid #b45813;padding:12px}
section{background:#e9f7f4;padding:14px;border-radius:10px;margin:12px 0}summary{cursor:pointer;padding:6px 0}
div{overflow:auto;margin:12px 0}table{font-size:14px;white-space:nowrap;border-collapse:collapse;width:100%}
th,td{text-align:right;padding:8px;border-bottom:1px solid #d6e3e9}th{background:#e4f5f1}
th:first-child,td:first-child{position:sticky;left:0;text-align:left;background:#eef5fa}details td:first-child{position:static}
svg{display:block;max-width:720px;width:100%;margin:auto;fill:#163448;font-size:15px}
</style></head><body><header><small>ChargePilot-tide / RC.19 · 本地合成实验，不是安装包或实测</small>
<h1>读数来回跳时，还要多等一分钟再升流吗？</h1>
<a href="#curves">逐秒曲线</a><a href="#cost">限幅与电量</a><a href="#fresh">新参数验证</a><a href="#history">历史回测</a></header>
<p>主对照：RC.18 → 过滤抖动。只改一处：温度来回跳动时，不再把短窗均值趋平当作充分证据，
不额外追加 60 秒间隔。保留原有等待、余热、提前降流和断采保护，不直接要求升流。</p>''')
    headline(fresh, '冻结后新参数')
    headline(history, '历史息屏回测')
    loss = prior.delta(prior.pairs(normal, 'filtered', 'combined'), 'end_pct')
    print(f'<aside>原 600 组平均末电量较 RC.13 少 {loss:.4f} 个百分点，损失 ≤1 个百分点目标'
          f'{"未达成" if loss > 1 else "已达成"}。过滤版能修复部分旧反例，也使部分原本不过墙的工况超墙。'
          '本轮不替换原策略，不接入实机。</aside>')
    print('''<details><summary>八种策略如何对照？</summary>
<p>RC.13 只作充入量基准。完整降流为 RC.18 的 full_cut：重复边沿也完整降流，再限制回升，并在高温触底后缓慢恢复。
在此基础上只加升后等待叫“只加间隔”，只加持续单格回温后的提前降流叫“只加提前降流”。两项合并即 RC.18。</p>
<p>过滤版在最近 40 点内至少 3 次升、3 次降时停用额外间隔。下列两项分别叠加在过滤版上，互不叠加：</p>
<ul><li>再限升幅：在仍需追加间隔时，用最近 40 点和 120 秒指数均方电流估算待显现发热，限制本次已批准的升流步幅。</li>
<li>过滤＋试升：不在触底观察期，已到回升上限、留有余量、读数及实测电流持续稳定至少 240 秒，尝试一次不超过 50 mA 的补偿。每次建立上限最多一次。</li></ul></details>
<p>每组从 15% 开始充电两小时。按模拟电芯严格高于 43°C 的时间统计，每 0.1 秒判断一次。末电量用来比较充入量，不是能量转换效率。
表格可横滑，八策略表中的增加与新增均相对 RC.18。新增指原来不超墙、现在超墙，计入延长。工况依次为负载 / 热容 J/K / 内阻 mΩ / 传感器时间常数 s / 时钟 / 读数扰动。</p>
<h2 id="curves">逐秒诊断</h2>''')
    if traces:
        print('<p>温度每秒一点，阶梯线为目标电流，紫色为断采；重合时绿色覆盖橙色。局部曲线可能不含峰值。'
              '分段表按实际模拟电流逐 0.1 秒累加电芯内阻发热，不是整机热量或电芯储热。</p>')
        chatter(traces)
    example(runs, traces, prior.ADDED, '旧版新增超墙 · 先看首次分歧', 970, 1270)
    if traces:
        print('<h3>同一工况 · 再看后续负载脉冲</h3>')
        chart(traces, prior.ADDED, 3150, 4050)
    example(runs, traces, BURST, '相反结果 · 少报叠加抖动，四次短中断（事后补录）', 1600, 2600)
    example(runs, traces, ADDED, '过滤后新增 · 缓变偏低叠加抖动与卡顿（事后补录）', 1600, 2500)
    example(runs, traces, prior.WORST, '旧版延长最多 · 长时间读数失败', 800, 2650)
    example(runs, traces, settle.LATE_RAMP, '卡顿前保留单格回温降流', 3550, 4150, 'full_cut')
    example(runs, traces, prior.LONG_STALL, '未解决 · 单格回温提前降流也会退步', 5000, 6300, 'full_cut')
    example(runs, traces, prior.MISSED, '未解决 · 缓变偏低但不抖动', 3100, 4150, 'full_cut')
    print('<details><summary>七秒卡顿：醒来后再执行保护</summary>')
    if traces:
        pts = traces[margin.STALL, 'filtered']
        print(f'<p>第 165 秒保护时限 {pts[165][3]} 秒，第 166–172 秒无调度，第 173 秒恢复时目标 {pts[173][2]} mA。</p>')
    example(runs, traces, margin.STALL, '无读数时不伪造控制动作', 120, 420)
    print('</details><h2 id="cost">分开看限幅与充入量</h2>')
    example(runs, traces, margin.EDGE, '限幅反例 · 更小的升幅不保证下一轮更凉', 2900, 4050, 'filtered', 'glide')
    print('<h3>原 600 组中的恒定负载 108 组</h3>')
    margin.table(steady.values(), METHODS, 'brake')
    example(runs, traces, settle.STEADY, '单次试升 · 末电量与调档次数', 1350, 3350, 'filtered', 'probe')
    for cases, name in ((normal, '原 600 组'), (history, '历史息屏'), (fresh, '新参数')):
        rows = prior.pairs(cases, 'filtered', 'probe')
        shorter, longer, added = prior.changes(rows)
        print(f'<p>{name}：单独试升后，{sum(a != b for a, b in rows)} 组指标改变。平均末电量变化 '
              f'{prior.delta(rows, "end_pct"):+.4f} 个百分点，目标变更合计 {sum(b["edits"]-a["edits"] for a, b in rows):+,} 次。'
              f'超墙 {shorter} 组缩短、{longer} 组延长，其中 {added} 组新增。</p>')
    print('''<h2 id="fresh">新参数验证 · 256 组</h2>
<p>四种负载 × 热容 93/133 J/K × 内阻 33/47 mΩ × 滞后 39/79 秒 × 两种时钟 × 四种读数条件。
在相同的八个时段成对模拟读数失败和调度卡顿。抖动使用新种子。只验证同一模型的新参数，不代表真实机型。
每张分组表拆分同一批结果，不能重复相加。</p>''')
    compare(fresh)
    noisy_cases(fresh)
    breakdown(fresh, -1, FRESH)
    breakdown(fresh, 4, dict(glide_fail='读取失败', glide_stall='调度卡顿'))
    worse = [(g['filtered']['over_s']-g['brake']['over_s'], k) for k, g in fresh.items()
             if g['filtered']['over_s'] > g['brake']['over_s']]
    for change, key in sorted(worse, reverse=True)[:2]:
        example(fresh, None, key, f'新参数退步 · 多超墙 {change:.1f} 秒（事后按时长排序，仅汇总）')
    print('<details><summary>预选的两组脉冲负载 · 读取失败与调度卡顿</summary>')
    example(runs, traces, FAIL, '预选新工况 · 读取失败', 1650, 2250)
    example(runs, traces, STALL, '配对新工况 · 调度卡顿', 1650, 2250)
    print('</details>')
    print('<h2 id="history">全部历史息屏回测 · 2,648 组</h2><p>含原 600 组和 RC.18 的 256 组验证，均不再算新验证。</p>')
    compare(history)
    noisy_cases(history)
    breakdown(history, -1, dict(normal='原 600 组', clean='无额外误差', low='少报', high='多报', noise='抖动',
                                low_noise='少报＋抖动', high_noise='多报＋抖动', wander='缓变偏低', wander_noise='缓变＋抖动'))
    print('<h3>原 600 组 · 末电量目标单独计分</h3>')
    margin.table(normal.values(), METHODS, 'brake')
    print(f'<p>总计 {len(runs):,} 组 × {len(METHODS)} 种策略。216 组游戏与压力按 40°C 温墙，各策略指标相同，不计入息屏统计。'
          f'每种策略 {sum(g["filtered"]["resumes"] for g in runs.values()):,} 次断采恢复，正目标首点升流为 0。'
          '控制器不读取模拟真温、热模型参数、注入扰动或未来负载。没有实机写入。</p></body></html>')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--trace', type=argparse.FileType('r'))
    args = parser.parse_args()
    runs = collect(sys.stdin)
    render(runs, read_trace(args.trace, runs) if args.trace else None)
