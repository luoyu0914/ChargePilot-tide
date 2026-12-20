"""Synthetic fixtures only. The process never sees a live sysfs or real profile."""
from pathlib import Path
import json, os, subprocess, sys, tempfile, time

daemon = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as temp:
    d = Path(temp)
    sysroot, mod = d/'fixture', d/'module'
    runtime = mod/'runtime'
    runtime.mkdir(parents=True)
    (mod/'profiles').mkdir()
    ps = 'sys/class/power_supply/'
    op = 'sys/class/oplus_chg/'
    def put(key, value):
        p = sysroot/key
        p.parent.mkdir(exist_ok=True, parents=True)
        p.write_text(str(value)+'\n')
    def probe(model='PJX110'):
        raw = subprocess.check_output(args+['--probe-only'], env=dict(env, CP_MODEL_NAME=model), timeout=6)
        return json.loads(raw)
    def wait(predicate):
        for _ in range(160):
            if proc.poll() is not None:
                raise AssertionError('daemon exited')
            if (runtime/'status.json').exists():
                state=json.loads((runtime/'status.json').read_text())
                if predicate(state):
                    assert state['auto_dry_run'] and state['effective_dry_run'] and state['unverified_device']
                    assert state['manual_charge_action']=='unavailable'
                    return state
            time.sleep(.075)
        raise AssertionError(state)
    def refresh():
        (runtime/'reprobe.trigger').write_text('1')
    def unit(val):
        # dev.2 user settings must never leak back into measured mA or power.
        (runtime/'pjx110.unit').write_text('PJX110:15:6.1.118:negative:'+val+'\n')
        refresh()
    for key,val in dict(brand='OnePlus',device='OP5D06L1',platform='pineapple',android=15,kernel='6.1.118-fixture').items(): put('mock_'+key,val)
    for key,val in {'battery/temp':310,'battery/capacity':54,'battery/status':'Discharging','battery/voltage_now':4200000,
                    'battery/current_now':250,'usb/online':0,'usb/input_current_limit':2100000,'battery/constant_charge_current_max':3100000}.items():put(ps+key,val)
    for key,val in {'battery/mmi_charging_enable':1,'battery/fast_charge':0,'usb/usb_status':0,
                    'battery/cool_down':0,'usb/fast_chg_type':0,'usb/otg_online':0,
                    'battery/battery_rm':2996,'battery/battery_fcc':4778,'common/bypass_charging':1}.items():put(op+key,val)
    put('mock_display','private text');put('mock_ota','PJX110_15.0.0.860(CN01)')
    put(op+'battery/voocchg_ing',1);put(op+'battery/chip_soc',54);put(op+'common/adapter_power',100000)
    put(ps+'battery/charge_counter',2996000)
    put('proc/charger/plc/current_protocol','VOOC[vooc]')
    put(op+'common/plc','status=2')
    put(op+'common/protocol_type',7)
    put(op+'battery/slow_chg_en','50,12,1,500')
    put(op+'common/chg_up_limit','1,80,0,75,1234')
    put(ps+'battery/input_suspend',0)
    put(ps+'battery/bypass_charging',0)
    put(op+'battery/bypass_charging','private-invalid')
    cfg='DRY_RUN=0\nPOLL_SEC=1\nUNPLUG_POLL_SEC=3\nHAL_OVERRIDE_ENABLE=1\nHAL_WIRED_NODE=/sys/class/power_supply/usb/input_current_limit\nHAL_STOP_NODE=/sys/class/oplus_chg/battery/mmi_charging_enable\n'
    (mod/'config.conf').write_text(cfg)
    (mod/'profiles/OP5D06L1.conf').write_text('WIRED_NODE=/sys/class/power_supply/battery/constant_charge_current_max\n')
    guarded=[sysroot/(ps+'usb/input_current_limit'),sysroot/(ps+'battery/constant_charge_current_max'),sysroot/(op+'battery/mmi_charging_enable')]
    guarded.extend(sysroot/p for p in [op+'common/bypass_charging',op+'battery/bypass_charging',ps+'battery/bypass_charging',ps+'battery/input_suspend'])
    baseline=[(p.read_bytes(),p.stat().st_mtime_ns) for p in guarded]
    env={k:v for k,v in os.environ.items() if not k.startswith('CP_')}
    env['CP_MODEL_NAME']='PJX110'
    args=[daemon,'--moddir',mod,'--sysfs-root',sysroot]
    q=probe('Other');assert q['backend']=='oplus:pjx110:unmatched' and not q['control_configured']
    put('mock_device','other');q=probe();assert q['backend']=='oplus:pjx110:unmatched' and not q['control_configured']
    assert probe('Other')['backend']=='override'  # neither identifier matches: unchanged behavior
    put('mock_device','OP5D06L1')
    for name,original in [('mock_platform','pineapple'),('mock_kernel','6.1.118-fixture'),('mock_brand','OnePlus'),('mock_android',15)]:
        put(name,'mismatch'); q=probe(); assert q['backend']=='oplus:pjx110:unmatched' and not q['control_configured'] and q['caps_mask']==0
        put(name,original)
    q=probe(); assert q['backend']=='oplus:pjx110:monitor' and not q['control_configured'] and q['caps_mask']==0
    (mod/'config.conf').write_text(cfg.replace('ENABLE=1','ENABLE=0'));assert not probe()['control_configured']
    (mod/'config.conf').write_text(cfg)
    proc=subprocess.Popen(args,env=env)
    try:
        st=wait(lambda s:s['source']=='none')
        assert not st['current_valid'] and st['raw_current']==250 and st['oplus']['unit']=='unknown'
        assert st['oplus']['usb_ua']==-1 and st['oplus']['fast']==0
        assert st['oplus']['rm']==2996 and st['oplus']['fcc']==4778 and st['oplus']['counter_uah']==2996000
        assert st['oplus']['bypass_common']==-1 and st['oplus']['watch']['samples']==0
        assert st['oplus']['firmware']=='PJX110_15.0.0.860(CN01)' and st['oplus']['adapter_mw']==-1
        unit('mA');put(ps+'battery/current_now',151)
        st=wait(lambda s:s['raw_current']==151);assert not st['current_valid'] and st['oplus']['unit']=='unknown'
        for key,val in {'battery/status':'Charging','battery/current_now':25,'usb/online':1,'usb/voltage_now':5000000,'usb/current_now':1450000}.items():put(ps+key,val)
        for key,val in {'battery/fast_charge':1,'usb/fast_chg_type':106,'usb/otg_online':1,'battery/cool_down':7}.items():put(op+key,val)
        st=wait(lambda s:s['source']=='wired' and s['oplus']['fast']==1)
        o=st['oplus'];assert o['estimate_ma']==-1 and o['usb_ua']==1450000 and o['fast_type']==106
        assert o['limit_ua']==2100000 and st['wired_readback']==-1 and o['otg']==1 and o['cool_down']==7
        assert o['bypass_common']==1 and o['bypass_battery']==0 and o['bypass_vendor']==-1
        assert o['plc_protocol']=='VOOC[vooc]' and o['plc_status']==2 and o['protocol_type']==7
        assert (o['slow_pct'],o['slow_watt'],o['slow_enable'],o['slow_limit'])==(50,12,1,500)
        assert (o['soc_enable'],o['soc_limit'],o['soc_recharge'])==(1,80,75) and 'callname' not in o
        assert (o['adapter_mw'],o['vooc_charging'],o['chip_soc'])==(100000,1,54)
        assert o['watch']['samples']>=1 and not o['watch']['changes'] and 'op_comparison' not in st
        put(op+'common/plc','status=0')
        st=wait(lambda s:s['oplus']['watch']['changes']==1)
        assert st['oplus']['watch']['previous']==2 and st['oplus']['watch']['soc']==54
        put('proc/charger/plc/current_protocol','BC1.2[buck]')
        wait(lambda s:s['oplus']['plc_protocol']=='BC1.2[buck]')
        put('proc/charger/plc/current_protocol','VOOC[vooc] "private text"')
        put(op+'common/plc','status=1|private text')
        put(op+'battery/slow_chg_en','50,12,1,500,extra')
        put(op+'common/chg_up_limit','1,80,0,75,private text')
        assert not st['applied_bypass'] and not st['hal']['true_bypass'] and st['hal']['caps_mask']==0
        put(ps+'usb/current_now',0);put(ps+'usb/voltage_now',9000000);put(ps+'battery/current_now',-2300)
        st=wait(lambda s:s['oplus']['estimate_ma']==4600);assert st['oplus']['usb_ua']==0
        assert not st['current_valid'] and st['power_mw']==0 and st['battery_status']=='Charging' and st['oplus']['mmi']==1
        assert st['oplus']['watch']['samples']==0
        assert st['oplus']['plc_protocol']=='' and 'private text' not in (runtime/'status.json').read_text()
        assert st['oplus']['plc_status']==st['oplus']['slow_enable']==st['oplus']['soc_enable']==-1
        on=int(time.time())+60
        def request(text):
            tmp=runtime/'req.tmp';tmp.write_text(text);tmp.rename(runtime/'pjx110.compare')
        for invalid in [f'1 {on}\n',f'{proc.pid} {on}\nextra',f'{proc.pid} 1\n']:
            request(invalid);put(ps+'battery/current_now',-2301)
            st=wait(lambda s:not (runtime/'pjx110.compare').exists() and s['raw_current']==-2301)
            assert 'op_comparison' not in st
        request(f'{proc.pid} {on}\n')
        st=wait(lambda s:s.get('op_comparison',{}).get('state')=='running')
        assert st['op_comparison']['on']==on and st['hal']['caps_mask']==0
        request(f'{proc.pid} 0\n');st=wait(lambda s:'op_comparison' not in s)
        put(ps+'battery/current_now',-640);put(op+'battery/cool_down',3)
        st=wait(lambda s:s['raw_current']==-640 and s['oplus']['cool_down']==3)
        assert st['oplus']['estimate_ma']==1280 and not st['applied_bypass']
        put(ps+'usb/online',0) # Generic fallback via Charging must not count as USB evidence.
        st=wait(lambda s:s['oplus']['usb_online']==0);assert st['oplus']['estimate_ma']==-1 and st['oplus']['stable']==0
        put(ps+'usb/online',1);put(ps+'battery/status','Full');put(ps+'battery/capacity',100)
        st=wait(lambda s:s['battery_status']=='Full');assert st['oplus']['estimate_ma']==-1
        (runtime/'charge.request').write_text('stop\n');(runtime/'session.request').write_text('amp_ma=1500\n')
        put(ps+'battery/current_now',-850000);put(op+'battery/fast_charge',2);put(ps+'usb/current_now','1000ua')
        st=wait(lambda s:s['raw_current']==-850000);assert not st['current_valid'] and st['oplus']['fast']==-1 and st['oplus']['usb_ua']==-1
        put('mock_ota','PJX110_15.0.0.860(CN01)private text')
        unit('uA');put(ps+'battery/current_now',-851000);st=wait(lambda s:s['raw_current']==-851000)
        assert not st['current_valid'] and st['oplus']['unit']=='unknown' and st['oplus']['estimate_ma']==-1
        wait(lambda s:s.get('oplus',{}).get('firmware')=='')
        put(ps+'battery/current_now','-1.5');st=wait(lambda s:not s['oplus']['raw_valid']);assert not st['current_valid']
        put(ps+'battery/current_now',-500);unit('invalid');st=wait(lambda s:s['oplus']['unit']=='unknown' and s['raw_current']==-500);assert not st['current_valid']
        assert not st['applied_bypass'] and not st['applied_stop']
        assert not (runtime/'charge.request').exists() and not (runtime/'session.request').exists()
    finally:
        proc.terminate();proc.wait(timeout=6)
    assert [(p.read_bytes(),p.stat().st_mtime_ns) for p in guarded]==baseline
    assert not (sysroot/'mock_micharge.log').exists()
    assert any(row.split(',')[4]=='' and row.split(',')[9]=='' for row in (runtime/'history.csv').read_text().splitlines()[1:])
    print('PASS: PJX110 scope, no control including stale overrides, unplugged/wired/zero-USB, unit changes, invalid values and history')
