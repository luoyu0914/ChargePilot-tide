from pathlib import Path as P
import tempfile, subprocess as sp, os, sys
source=P(__file__).resolve().parents[1]/'tools/TidePLC.sh'
script=P(sys.argv[1] if len(sys.argv)>1 else source).read_text()
assert script==source.read_text()
shell='/system/bin/sh' if P('/system/bin/sh').exists() else '/bin/sh'
assert not any(x in script for x in ('/data/adb','setprop ', 'service call', 'curl ', 'dumpsys ', 'pm ', 'input tap','app_process','nohup','su -c','rm -','eval '))
assert not any('>' in line.replace('2>/dev/null','').replace('>/dev/null','').replace('2>&1','') for line in script.split("| awk -v fw=\"$firmware\" '")[0].splitlines() if not line.startswith('#'))
with tempfile.TemporaryDirectory() as td:
    root=P(td);ps=root/'ps';op=root/'op';f=root/'fixture.sh'
    def put(key,v):
        p=root/key;p.parent.mkdir(exist_ok=True,parents=True);p.write_text(str(v)+'\n')
    for k,v in {'ps/usb/online':1,'ps/battery/status':'Charging','ps/battery/current_now':-2400,'ps/battery/charge_counter':3000000,'ps/battery/temp':298,'op/battery/cool_down':5,'op/usb/fast_chg_type':106,'op/battery/fast_charge':1,'op/battery/mmi_charging_enable':1,'op/usb/otg_online':1,'ps/usb/input_current_limit':2000000,'ps/usb/voltage_now':8858000,'ps/usb/current_now':0,'op/battery/serial_number':'never_collect_marker'}.items():put(k,v)
    for k,v in {'ps/battery/capacity':62,'op/common/plc':'status=1','op/common/protocol_type':7,
                'op/battery/slow_chg_en':'50,12,0,0','proc/charger/plc/current_protocol':'VOOC[vooc]'}.items():put(k,v)
    mock=r'''
dd(){
  [ "$2" = bs=128 ] && [ "$3" = count=1 ] || return 1
  [ "$MODE" != denied ] || return 1
  command dd "$@"
}
getprop(){ case "$1" in ro.build.display.id) printf '%s' "$ROM";; ro.product.brand) printf OnePlus;; ro.product.device) printf OP5D06L1;; ro.product.model) printf '%s' "$MODEL";; ro.board.platform) printf pineapple;; ro.build.version.release) printf '%s' "$ANDROID_TEST";; esac; }
uname(){ printf '6.1.118-test'; }
T=1797658242
date(){ if [ "$1" = '+%s' ]; then printf '%s' "$T"; else printf '%s %s' "$T" "$WALL"; fi; }
sleep(){ T=$((T+$1)); if [ "$MODE" = pause ] && [ "$part" = B ]; then T=$((T+12)); fi; }
'''
    sim=r'''
  if [ "$MODE" = edge ] && [ "${part:-}" = ON ] && [ "$n" = 2 ] && [ "$1" = "$op/common/plc" ]; then v=status=0; fi
  # Replay aggregate observations, not a claim about the unobserved switch gaps.
  if [ "$MODE" = second ] && [ "${part:-}" != '' ]; then
    case "$part" in
      A1) cur=-2717; q=22000; soc=66; temp=299; cool=5; uv=8875000;;
      B) cur=-2910; q=28000; soc=67; temp=298; cool=7; uv=8978000;;
      A2) cur=-2401; q=22000; soc=68; temp=295; cool=7; uv=8903000;;
      *) return;;
    esac
    case "$1" in
      */battery/current_now) v=$cur;; */battery/charge_counter) v=$((3000000+n*q/8));;
      */battery/capacity) v=$soc;; */battery/temp) v=$temp;; */battery/cool_down) v=$cool;;
      */usb/voltage_now) v=$uv;;
    esac
  fi
  if [ "${part:-}" = B ]; then
    case "$MODE:$1" in
      change:*/common/plc) v='status=2';;
      change:*/battery/current_now) v=4;;
      replay:*/battery/current_now) v=-640;;
      replay:*/battery/charge_counter) v=$((3000000+n*1000));;
      replay:*/common/plc) v='status=2';;
      replay:*/battery/cool_down) v=3;;
      change:*/battery/status) v='Not charging';;
      change:*/battery/mmi_charging_enable) v=0;;
      change:*/battery/cool_down) v=2;;
      change:*/usb/fast_chg_type) v=0;;
      change:*/usb/current_now) v=1010000;;
      change:*/battery/charge_counter) v=3020000;;
      unplug:*/usb/online) v=0;;
      missing:*/battery/current_now) v='NaN';;
      mixed:*/battery/current_now) case "$n" in 0) v=250;;1) v=-999999;; *) v=-300;; esac;;
      mixed:*/battery/cool_down) if [ "$n" = 1 ]; then v=3; fi;;
      jitter:*/battery/charge_counter) v=$((3000000-n*100));;
    esac
  fi
  if [ "${part:-}" != '' ] && [ "$MODE" = change ] && [ "$part" != B ] && [ "$1" = "$psroot/battery/charge_counter" ]; then v=$((3000000+n*1000)); fi
'''
    sim+='''
  if [ "$MODE" = replay ] && [ "${part:-}" != B ]; then
    case "$1" in
      */battery/current_now) if [ "${part:-}" = A1 ]; then v=-2798; else v=-3279; fi;;
      */battery/charge_counter) v=$((3000000+n*3000));;
    esac
  fi
'''
    txt=script.replace('export PATH','export PATH\n'+mock).replace('$(id -u 2>/dev/null)','0').replace('psroot=/sys/class/power_supply',f'psroot={ps}').replace('op=/sys/class/oplus_chg',f'op={op}').replace('|| :; } 2>/dev/null','|| :; } 2>/dev/null\n'+sim)
    txt=txt.replace('/proc/charger/plc/current_protocol',str(root/'proc/charger/plc/current_protocol'))
    if shell=='/bin/sh':txt=txt.replace('PATH=/system/bin','PATH=/usr/bin:/bin')
    f.write_text(txt)
    def test(mode,checks,code=0,model='PJX110',android='15',wall='13 29 15',arg='compare',rom='never_collect_marker'):
        before={p:(p.stat().st_mtime_ns,p.read_bytes()) for p in root.rglob('*') if p.is_file()}
        r=sp.run([shell,'-eu',str(f),arg],capture_output=True,text=True,env=dict(os.environ,MODE=mode,MODEL=model,ANDROID_TEST=android,WALL=wall,ROM=rom),timeout=15)
        if arg=='snapshot':assert '【请截图】' not in r.stdout and '回游戏' not in r.stdout
        if mode=='change':print(r.stdout)
        assert r.returncode==code and all(s in r.stdout for s in checks) and 'never_collect_marker' not in r.stdout,(mode,r.returncode,r.stdout,r.stderr)
        assert not r.stderr,(mode,r.stderr)
        if code:assert '【请截图】' not in r.stdout
        assert before=={p:(p.stat().st_mtime_ns,p.read_bytes()) for p in root.rglob('*') if p.is_file()}
        print('PASS:',mode)
    test('change',['13:30:00','13:30:30','13:31:00','电池状态  C | N | C','电池电流  -2400 | 4 | -2400','快充类型  106 | 0 | 106','MMI  1 | 0 | 1','USB 电流  0 | 1010000 | 0','电量计增量  +8000 | +0 | +8000'])
    test('normal',['电池状态  C | C | C','电池电流  -2400 | -2400 | -2400','快充类型  106 | 106 | 106','USB 电流  0 | 0 | 0'])
    test('mixed',['电池电流  -2400 | -300 | -2400','cool_down  5 | 5/3 | 5'])
    test('missing',['电池电流  -2400 | -- | -2400'])
    test('jitter',['电量计增量  +0 | -800 | +0'])
    test('rollover',['00:00:00','00:00:30','00:01:00'],wall='23 59 10')
    test('leading-zero',['08:10:00','08:10:30','08:11:00'],wall='08 09 08')
    test('unplug',['[P4]'],1);test('pause',['[T3]'],1)
    test('other',['[R4]'],1,model='Other');test('version',['[R4]'],1,android='16')
    test('replay',['电池电流  -2798 | -640 | -3279','电量计增量  +24000 | +8000 | +24000',
                   'PLC 状态码  1 | 2 | 1','PLC 协议  VOOC[vooc] | VOOC[vooc] | VOOC[vooc]',
                   '电量 %  62 | 62 | 62','慢充设置原值  50,12,0,0 | 50,12,0,0 | 50,12,0,0'])
    proto='proc/charger/plc/current_protocol'
    test('edge',['PLC 状态码  1 | 1 | 1','开附近 秒:码  -4:1 -2:1 +0:0 +2:1 +4:1 +6:1','捕获 PLC 码变化'])
    test('denied',['PLC 协议 / 驱动：读取失败'],arg='snapshot')
    put(proto,'BC1.2[buck]');test('bc12',['BC1.2[buck]','固件：PJX110_15.0.0.860(CN01)'],arg='snapshot',rom='PJX110_15.0.0.860(CN01)')
    put(proto,'other.name[buck]');test('bad-dot',['格式不符','固件：未识别'],arg='snapshot',rom='PJX110_15.0.0.860(CN01)never_collect_marker')
    put(proto,'NULL');test('null-protocol',['无协议对象'],arg='snapshot')
    put(proto,'');test('empty-protocol',['空值'],arg='snapshot')
    (root/proto).unlink()
    put('op/common/plc','status=2');put('op/common/protocol_type',2);put('op/battery/slow_chg_en','0,0,0,0')
    test('second',['PLC 状态码  2 | 2 | 2','PLC 协议  路径不可见 | 路径不可见 | 路径不可见','39 次 PLC 回读相同',
                   '电量 %  66 | 67 | 68','原厂协议码  2 | 2 | 2','慢充设置原值  0,0,0,0 | 0,0,0,0 | 0,0,0,0',
                   '电池电流  -2717 | -2910 | -2401','电量计增量  +22000 | +28000 | +22000','跨度(秒)  16 | 16 | 16',
                   '温度原值  299 | 298 | 295','cool_down  5 | 7 | 7','USB 电压  8875000 | 8978000 | 8903000'])
    put('op/common/plc','status=1|never_collect_marker');put('op/battery/slow_chg_en','50,12,1,never_collect_marker')
    put('proc/charger/plc/current_protocol','never_collect_marker')
    test('private',['PLC 状态码  - | - | -'])
    put('ps/battery/status','Full');test('full',['电池状态  F | F | F']);put('ps/battery/status','Charging')
    put('ps/battery/status','Unknown');test('unknown',['[P2]'],1);put('ps/battery/status','Charging')
    put('ps/battery/current_now','n/a');test('unreadable',['[P3]'],1)
    put('ps/usb/online',0);test('offline',['[P1]'],1)
