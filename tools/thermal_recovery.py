"""Check the complete --recovery grid and render a standalone simulation report."""
import csv
import sys
from itertools import product
from statistics import mean

from thermal_dynamic import PROFILES

METHODS = dict(fallback='原回退', hold='只保留上限', quick5='保留＋5 秒', quick10='保留＋10 秒',
               timeout35='10 秒窗＋35 秒超时', timeout10='10 秒窗＋10 秒超时')
CLOCKS = dict(regular=0, jitter=0, drift=0, stall=5, failure=5, mixed=5, burst=4, long_fail=2, long_stall=2)
NAMES = dict(stall='调度卡顿', failure='读取失败', mixed='混合中断', burst='连续四次断采',
             long_fail='长时间读取失败', long_stall='长时间调度卡顿')
HEADER = ('profile,cell_J_K,mOhm,lag_s,clock,method,peak_C,over_s,end_pct,stop_s,'
          'edits,resumes,up_on_resume,cuts,guarded_resumes').split(',')


def collect(stream):
    reader = csv.reader(stream)
    assert next(reader) == HEADER
    runs = {}
    for key in product(PROFILES, ('85', '110', '140'), ('24', '42'), ('12', '48'), CLOCKS):
        clock = key[-1]
        group = runs[key] = {}
        for method in METHODS:
            row = next(reader, [])
            assert tuple(row[:6]) == (*key, method), (key, method)
            peak, over, soc, stop = map(float, row[6:10])
            edits, resumes, ups, cuts, guarded = map(int, row[10:])
            assert 0 < peak < 90 and 0 <= over <= 7200 and 15 <= soc <= 100 and 0 <= stop <= 7200
            assert edits >= 0 and resumes == CLOCKS[clock] and 0 <= ups <= resumes
            assert not ups or method == 'fallback'
            assert 0 <= guarded <= resumes and (not guarded or method.startswith('timeout'))
            assert cuts >= 0 and (not cuts or method not in ('fallback', 'hold'))
            group[method] = (peak, over, soc, stop, edits, resumes, ups, cuts, guarded)
        if not CLOCKS[clock]:
            assert len(set(group.values())) == 1
        if clock not in ('long_fail', 'long_stall'):
            assert group['quick10'] == group['timeout35']
        if clock == 'long_stall':
            assert group['timeout10'] == group['timeout35']
    assert next(reader, None) is None
    return runs


def table(groups):
    rows = ['<div><table><tr><th>策略</th><th>首点升流</th><th>超温组数</th><th>超温总秒数</th>'
            '<th>最高温 °C</th><th>平均末电量</th><th>新增超温</th><th>时长增加</th></tr>']
    for method, label in METHODS.items():
        peaks, over, soc, _, _, resumes, ups, _, _ = zip(*(g[method] for g in groups))
        new = sum(g['hold'][1] == 0 < g[method][1] for g in groups)
        worse = sum(g['hold'][1] < g[method][1] for g in groups)
        rows.append(f'<tr><td>{label}</td><td>{sum(ups)}/{sum(resumes)}</td>'
                    f'<td>{sum(t > 0 for t in over)}/{len(groups)}</td><td>{sum(over):,.1f}</td>'
                    f'<td>{max(peaks):.3f}</td><td>{mean(soc):.2f}%</td><td>{new}</td><td>{worse}</td></tr>')
    return ''.join(rows) + '</table></div>'


def render(runs):
    print('''<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>潮汐 RC.11 · 断采恢复</title>
<style>body{max-width:1000px;margin:auto;padding:18px;color:#16354b;font:16px/1.65 system-ui}
h1{font-size:1.6em}h2{font-size:1.2em}small{color:#24655b}div{overflow:auto;margin:12px 0}
table{border-collapse:collapse;width:100%;font-size:14px;white-space:nowrap}th,td{padding:8px;text-align:right;
border-bottom:1px solid #dde6eb}th{background:#edf6f4}td:first-child,th:first-child{text-align:left;
position:sticky;left:0;background:#eef5fa}summary{cursor:pointer;padding:8px 0;color:#146154}</style>
<small>ChargePilot-tide / RC.11 · 仅合成数据，不是设备测量或实机配置</small>
<h1>读取恢复后，电流目标会反弹吗？</h1>
<p>5 种负载 × 12 套热参数 × 9 种时钟 × 6 种策略。每条模拟两小时。无中断的三种时钟只校验一致性，不计入下表。</p>
<p>恢复后以最后可信目标为上限，允许原引擎更严格的限制。短窗只降不升，长窗另收集 41 个连续样本。
超时方案另从最后有效点起计时，到期将模拟上限收紧到配置下限；调度卡顿时只能醒来后执行。</p>
<p>首点升流只计从正目标升高。超温按模型电芯温度严格超过温墙统计，覆盖整段两小时。
最后两列均相对“只保留上限”，分别统计原来未超温而现在超温、以及超温时长增加的组数。表格可横滑。</p>''')
    for profiles, label in [(PROFILES[:3], '息屏 · 43°C'), (PROFILES[3:4], '游戏 · 40°C'),
                            (PROFILES[4:], '高热压力 · 40°C')]:
        cases = [(k, g) for k, g in runs.items() if k[0] in profiles and CLOCKS[k[-1]]]
        print(f'<h2>{label}</h2>', table([g for k, g in cases]))
        for clock, name in NAMES.items():
            print(f'<details><summary>{name}</summary>', table([g for k, g in cases if k[-1] == clock]),
                  '</details>')
        print('<details><summary>反例：只保留上限未超温，加入短窗或超时后超温</summary>',
              '<div><table><tr><th>策略</th><th>负载</th><th>中断</th><th>热容 J/K</th><th>内阻 mΩ</th>',
              '<th>滞后 s</th><th>原峰温 °C</th><th>新峰温 °C</th><th>超温秒数</th></tr>')
        for (scene, capacity, resistance, lag, clock), group in cases:
            for method, values in group.items():
                if method not in ('fallback', 'hold') and group['hold'][1] == 0 < values[1]:
                    print(f'<tr><td>{METHODS[method]}</td><td>{scene}</td><td>{NAMES[clock]}</td>',
                          f'<td>{capacity}</td><td>{resistance}</td><td>{lag}</td>',
                          f'<td>{group["hold"][0]:.4f}</td><td>{values[0]:.4f}</td><td>{values[1]}</td></tr>')
        print('</table></div></details>')
    print('''<p>普通中断持续 3–30 秒；连续四次中断之间均不足 40 秒；长中断分别持续 60 和 120 秒。
温度与电流受热模型、负载和传感器滞后影响，不能据此设定真实设备的超时或电流。持续外热可能超过限流能力。</p></html>''')


if __name__ == '__main__':
    if not __debug__:
        raise SystemExit('Run without -O: validation requires assertions')
    render(collect(sys.stdin))
