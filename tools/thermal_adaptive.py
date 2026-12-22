"""Validate paired --adaptive trajectories and render a local, script-free report."""
import csv
import sys
from itertools import product
from statistics import mean

from thermal_recovery import CLOCKS, HEADER, NAMES, PROFILES

METHODS = dict(timeout10='固定 10 秒', early_only='提前收紧', adaptive='提前＋延长')
FIELDS = HEADER + ['timeout5', 'timeout10', 'timeout20', 'forced_cuts', 'floor_s']
GAPS = dict(CLOCKS, shift_fail=7, shift_stall=7, check_mixed=7)
LABELS = dict(NAMES, shift_fail='错峰读取失败', shift_stall='错峰卡顿', check_mixed='新时钟混合中断')


def grid():
    for profile in PROFILES:
        for params in [((85, 110, 140), (24, 42), (12, 48), CLOCKS),
                       ((95, 125), (28, 38), (18, 36, 54), ('shift_fail', 'shift_stall')),
                       ((90, 120, 150), (26, 36, 46), (15, 45), ('check_mixed',))]:
            for c, r, lag, clock in product(*params):
                yield profile, str(c), str(r), str(lag), clock


def collect(stream):
    reader = csv.reader(stream)
    assert next(reader, None) == FIELDS
    runs = {}
    for key in grid():
        group = runs[key] = {}
        idle = key[0] in PROFILES[:3]
        count = GAPS[key[-1]]
        for method in METHODS:
            row = next(reader, [])
            assert len(row) == len(FIELDS) and tuple(row[:6]) == (*key, method), (key, method)
            peak, over, soc, stop = map(float, row[6:10])
            edits, resumes, ups, cuts, guarded, early, normal, late, forced = map(int, row[10:19])
            floor = float(row[-1])
            assert 0 < peak < 90 and 0 <= over <= 7200 and 15 <= soc <= 100
            assert not over or peak >= (43 if idle else 40)
            assert 0 <= stop <= 7200 and 0 <= floor <= 7200-stop+1e-6
            assert edits >= 0 and resumes == count and ups == 0 and 0 <= cuts <= edits
            assert 0 <= forced <= guarded <= count and min(early, normal, late) >= 0
            assert early+normal+late <= count and (not idle or early+normal+late == count)
            assert method == 'adaptive' or not late
            assert method != 'timeout10' or not early
            group[method] = dict(zip(FIELDS[6:], (peak, over, soc, stop, edits, resumes, ups, cuts,
                                                 guarded, early, normal, late, forced, floor)))
        if not count or not idle:
            assert group['timeout10'] == group['early_only'] == group['adaptive'], key
        if key[-1] == 'long_stall':
            # No calls while stalled; either deadline has passed on wake.
            for field in FIELDS[6:15] + FIELDS[-2:]:
                assert len({g[field] for g in group.values()}) == 1
    assert next(reader, None) is None
    return runs


def table(cases):
    print('<div><table><tr><th>策略</th><th>超温总秒数</th><th>变化</th><th>超温组数</th>',
          '<th>最高温 °C</th><th>平均末电量</th><th>强制降底</th><th>下限总秒数</th>',
          '<th>时长增加</th><th>新增超温</th><th>5 / 10 / 20 秒档</th><th>恢复升流</th></tr>')
    base = sum(g['timeout10']['over_s'] for _, g in cases)
    for method, label in METHODS.items():
        rows = [g[method] for _, g in cases]
        total = {field: sum(r[field] for r in rows) for field in FIELDS[6:]}
        worse = sum(g[method]['over_s'] > g['timeout10']['over_s'] for _, g in cases)
        new = sum(g['timeout10']['over_s'] == 0 < g[method]['over_s'] for _, g in cases)
        hot = sum(r['over_s'] > 0 for r in rows)
        change = f'{100*(total["over_s"]/base-1):+.2f}%' if base and method != 'timeout10' else '—'
        print(f'<tr><td>{label}</td><td>{total["over_s"]:,.1f}</td><td>{change}</td>',
              f'<td>{hot}/{len(rows)}</td><td>{max(r["peak_C"] for r in rows):.3f}</td>',
              f'<td>{mean(r["end_pct"] for r in rows):.3f}%</td><td>{total["forced_cuts"]}</td>',
              f'<td>{total["floor_s"]:,.1f}</td><td>{worse}</td><td>{new}</td>',
              f'<td>{total["timeout5"]} / {total["timeout10"]} / {total["timeout20"]}</td>',
              f'<td>{total["up_on_resume"]}/{total["resumes"]}</td></tr>')
    print('</table></div>')


def render(runs):
    print('''<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>潮汐 RC.12 · 自适应失联保护</title>
<style>body{margin:auto;max-width:1100px;padding:18px;color:#16354b;font:16px/1.65 system-ui}
h1{font-size:1.5em}h2{font-size:1.2em}small,summary{color:#156354}summary{cursor:pointer;padding:7px 0}
div{overflow:auto;margin:12px 0}table{border-collapse:collapse;font-size:14px;white-space:nowrap;width:100%}
th,td{padding:9px;text-align:right;border-bottom:1px solid #dce6eb}th{background:#e7f5ef}
th:first-child,td:first-child{text-align:left;background:#eef5fa;position:sticky;left:0}</style>
<small>ChargePilot-tide / RC.12 · 离线模拟，不是实机读数或配置</small>
<h1>断采后应当提前收紧，还是延长等待？</h1>
<p>三种方案均继承有效上限，只允许更严格的限制。以最后一次有效读数为计时起点；卡顿时只能在醒来后执行。</p>
<p><b>固定 10 秒</b>：RC.11 对照。<b>提前收紧</b>：高风险时第 5 秒将上限与下限的差额减半，最迟第 10 秒降到下限。
<b>提前＋延长</b>：另允许低电流、温度稳定且余量充足时等到第 20 秒。仅息屏非游戏尝试自适应。</p>
<p>每条模拟两小时。超温按模型电芯温度严格超过温墙计时；变化、时长增加和新增超温均相对固定 10 秒。
强制降底只计超时确实将较高目标压至下限的次数；下限总秒数包括其他原因，不含停充。
档位统计是中断前选定的时机，不表示真的触发；无有效状态时不选档。表格可横滑。</p>''')
    idle = [(k, g) for k, g in runs.items() if k[0] in PROFILES[:3] and GAPS[k[-1]]]
    for title, clocks in [('原工况 · 息屏 43°C', CLOCKS), ('错峰探索 · 息屏 43°C', ('shift_fail', 'shift_stall')),
                          ('混合验证 · 息屏 43°C', ('check_mixed',))]:
        cases = [(k, g) for k, g in idle if k[-1] in clocks]
        print(f'<h2>{title}</h2>')
        table(cases)
        if len(clocks) > 1:
            for clock in clocks:
                if GAPS[clock]:
                    print(f'<details><summary>{LABELS[clock]}</summary>')
                    table([(k, g) for k, g in cases if k[-1] == clock])
                    print('</details>')
    print('<h2>反例 · 固定 10 秒未超温的工况</h2>',
          '<div><table><tr><th>策略</th><th>负载</th><th>中断</th><th>热容 J/K</th><th>内阻 mΩ</th>',
          '<th>滞后 s</th><th>原峰温 °C</th><th>新峰温 °C</th><th>超温秒数</th></tr>')
    for (scene, c, r, lag, clock), group in idle:
        for method, v in group.items():
            ref = group['timeout10']
            if ref['over_s'] == 0 < v['over_s']:
                print(f'<tr><td>{METHODS[method]}</td><td>{scene}</td><td>{LABELS[clock]}</td>',
                      f'<td>{c}</td><td>{r}</td><td>{lag}</td><td>{ref["peak_C"]:.5f}</td>',
                      f'<td>{v["peak_C"]:.5f}</td><td>{v["over_s"]}</td></tr>')
    print('</table></div><h2>不改变策略的对照</h2>')
    for profile, title in [('game', '游戏'), ('stress', '高热压力')]:
        print(f'<details><summary>{title} · 40°C</summary>')
        table([(k, g) for k, g in runs.items() if k[0] == profile and GAPS[k[-1]]])
        print('</details>')
    print('''<p>共 750 组 × 3 条轨迹。180 组无中断工况仅检查一致性，未纳入表格。错峰用于探索，混合验证使用另一套热参数、
时钟种子和中断时刻。多种负载各自反馈，结果不能代表真实设备或统计置信度。</p></html>''')


if __name__ == '__main__':
    if not __debug__:
        raise SystemExit('Run without -O: validation requires assertions')
    render(collect(sys.stdin))
