"""Simulated PJX110 only: exercise the packaged daemon against isolated files."""
import json,os,struct,subprocess as sp,sys,tempfile,time
from pathlib import Path as P

with tempfile.TemporaryDirectory() as td:
    r=P(td); run=r/'runtime';run.mkdir();op='sys/class/oplus_chg/';ps='sys/class/power_supply/'
    def put(k,v):
        p=r/k;p.parent.mkdir(exist_ok=True,parents=True);q=p.with_suffix('.new');q.write_text(str(v)+'\n');q.replace(p)
    boot='11111111-1111-1111-1111-111111111111'
    put('proc/sys/kernel/random/boot_id',boot)
    for k,v in {'brand':'OnePlus','device':'OP5D06L1','android':15,'platform':'pineapple','kernel':'6.1.118-fixture','ota':'PJX110_15.0.0.860(CN01)'}.items():put('mock_'+k,v)
    for k,v in {'battery/temp':300,'battery/capacity':62,'battery/status':'Charging','battery/voltage_now':4000000,'battery/current_now':-2450,'usb/online':1}.items():put(ps+k,v)
    for k,v in {'battery/mmi_charging_enable':1,'battery/fast_charge':1,'battery/slow_chg_en':'0,0,0,0','common/plc':'status=37','common/chg_up_limit':'0,80,0,75,0','common/protocol_type':2,'usb/usb_status':0}.items():put(op+k,v)
    # Synthetic nonstandard enum: prove there are no magic 0/1/2 status constants.
    names=b'\0plc_enable_status\0PLC_STATUS_DISABLE\0PLC_STATUS_ENABLE\0PLC_STATUS_NOT_ALLOW\0'
    t=struct.pack('<III',1,6<<24|3,4)+b''.join(struct.pack('<II',names.index(n),v) for n,v in [(b'PLC_STATUS_ENABLE',41),(b'PLC_STATUS_DISABLE',37),(b'PLC_STATUS_NOT_ALLOW',0)])
    btf=r/'sys/kernel/btf/vmlinux';btf.parent.mkdir(parents=True);btf.write_bytes(struct.pack('<6I',0x1eb9f,24,0,len(t),len(t),len(names))+t+names)
    if len(sys.argv)>2:sp.run([P(sys.argv[2]).resolve(),r],check=True,timeout=12)
    btf.write_bytes(b'invalid');put(op+'battery/slow_chg_en','0,0,0,0')
    daemon=P(sys.argv[1]).resolve();env={k:v for k,v in os.environ.items() if not k.startswith('CP_')};env['CP_MODEL_NAME']='PJX110'
    args=[daemon,'--moddir',r,'--sysfs-root',r]
    cfg='POLL_SEC=1\nUNPLUG_POLL_SEC=3\nDRY_RUN=0\n';put('config.conf',cfg)
    mmi=r/op/'battery/mmi_charging_enable'; journal=run/'pjx110.lease0'
    def start():return sp.Popen(args,env=env)
    def wait(fn):
        for _ in range(160):
            assert proc.poll() is None
            if (run/'status.json').exists():
                s=json.loads((run/'status.json').read_text());n=s.get('oplus',{}).get('native',{})
                if s['pid']==proc.pid and n and fn(s,n):return s,n
            time.sleep(.06)
        raise AssertionError((n,s.get('reason')))
    def ask(mask=1,age=0):put('runtime/pjx110.control0',f'v1 {proc.pid} {int(time.time())-age} {mask} 50 12')
    def arm():
        ask();s,n=wait(lambda s,n:n['armed']==1);assert not s['effective_dry_run'] and s['hal']['caps_mask']==80 and not s['hal']['true_bypass']
    def stop():
        put('runtime/charge.request','stop');wait(lambda s,n:s['applied_stop']);assert mmi.read_text().strip()=='0' and journal.exists()
    proc=start()
    try:
        s,n=wait(lambda s,n:n['available']==7);assert not n['plc_enum'] and s['effective_dry_run']
        ask(8);wait(lambda s,n:n['result']=='rejected' and not n['armed'])
        ask(age=90);wait(lambda s,n:not (run/'pjx110.control0').exists() and not n['armed'])
        arm();stop();ask(0);wait(lambda s,n:not n['armed'] and not n['held']);assert mmi.read_text().strip()=='1'
        print('PASS: malformed BTF locks PLC, stale requests ignored, session opt-in, manual stop and release')
        arm();stop();proc.kill();proc.wait(timeout=5);assert journal.exists()
        proc=start();s,n=wait(lambda s,n:n['result']=='restored');assert not n['armed'] and not journal.exists() and mmi.read_text().strip()=='1'
        arm();stop();put(ps+'usb/online',0);put(ps+'battery/status','Discharging');wait(lambda s,n:not n['armed']);assert mmi.read_text().strip()=='1'
        put(ps+'usb/online',1);put(ps+'battery/status','Charging');wait(lambda s,n:n['available']==7)
        arm();stop();put('config.conf',cfg.replace('DRY_RUN=0','DRY_RUN=1'));wait(lambda s,n:s['dry_run_config'] and not n['armed']);assert mmi.read_text().strip()=='1'
        print('PASS: daemon crash, reconnect and dry-run restoration; opt-in is never replayed')
        put('config.conf',cfg);wait(lambda s,n:n['available']==7);arm();stop();put('disable',1);proc.wait(timeout=6);assert mmi.read_text().strip()=='1' and not journal.exists()
        (r/'disable').unlink();put('mock_ota','PJX110_15.0.0.862(CN01)');proc=start();wait(lambda s,n:not n['ready']);ask();wait(lambda s,n:n['result']=='rejected');assert mmi.read_text().strip()=='1'
        print('PASS: disable marker restores; different OTA refuses native activation')
        def restart():
            global proc
            proc.terminate();proc.wait(timeout=6);proc=start()
        put('mock_ota','PJX110_15.0.0.861(CN01)')
        put(op+'common/plc','status=2');put('proc/charger/plc/current_protocol','VOOC[vooc]')
        put(op+'usb/fast_chg_type',106);put(op+'common/adapter_power',100000)
        put(ps+'usb/voltage_now',9002000);put(ps+'usb/current_now',0);put(ps+'battery/current_now',-1846)
        put(op+'battery/chip_soc',86);put(ps+'battery/charge_counter',3552000)
        restart();s,n=wait(lambda s,n:n['checking']==7 and not n['available'])
        assert n['ready'] and not n['armed'] and not n['plc_enum'] and s['effective_dry_run']
        assert s['oplus']['plc_protocol']=='VOOC[vooc]' and s['oplus']['plc_status']==2 and s['oplus']['usb_ua']==0
        wait(lambda s,n:n['available']==7);assert mmi.read_text().strip()=='1' and not journal.exists()
        ask(8);wait(lambda s,n:n['result']=='rejected' and not n['armed'])
        arm();stop();ask(0);wait(lambda s,n:not n['armed'] and not n['held']);assert mmi.read_text().strip()=='1'
        def auto(on):put('runtime/pjx110.control0',f'v2 {proc.pid} {int(time.time())} {on} 0 0')
        slow=r/op/'battery/slow_chg_en';slow.chmod(0o444)
        wait(lambda s,n:n['available']==5 and n['readonly']==2);auto(1)
        wait(lambda s,n:n['armed']==5 and n['automatic']);slow.chmod(0o600)
        s,n=wait(lambda s,n:n['automatic'] and n['armed']==7)
        assert not s['hal']['wired_curr'] and n['policy_ma']>0 and s['limit_result']=='no_svooc'
        put('runtime/session.request','amp_ma=2000');wait(lambda s,n:n['policy_ma']==2000)
        put('runtime/session.request','bypass=1');wait(lambda s,n:not (run/'session.request').exists() and n['policy_ma']==2000)
        # Model a delayed kernel show() update after a three-field store.
        put(op+'battery/voocchg_ing',1)
        s,n=wait(lambda s,n:s['limit_result']=='step_pending' and n['watt']==22)
        assert slow.read_text()=='100,22,1' and n['vote_ma']==2000
        put(op+'battery/slow_chg_en','100,22,1,1900')
        s,n=wait(lambda s,n:s['limit_result']=='step_readback');assert s['oplus']['slow_limit']==1900
        put('runtime/session.request','amp_ma=3000');wait(lambda s,n:n['watt']==33)
        assert slow.read_text()=='100,33,1'
        put(op+'battery/slow_chg_en','100,33,1,2700');wait(lambda s,n:s['limit_result']=='step_readback')
        put(op+'battery/voocchg_ing',0)
        for _ in range(150):
            if slow.read_text()=='100,33,0':break
            time.sleep(.015)
        assert slow.read_text()=='100,33,0';put(op+'battery/slow_chg_en','100,33,0,0')
        wait(lambda s,n:not n['held'] and n['slow_disabled_only'] and not n['blocked'])
        print('PASS: late writable slow interface, daemon mA changes, delayed four-field show and protocol exit')
        stop();restart();s,n=wait(lambda s,n:n['automatic'] and n['armed']==7)
        assert not s['applied_stop'] and not s['session_active'] and mmi.read_text().strip()=='1'
        put(ps+'usb/online',0);put(ps+'battery/status','Discharging');wait(lambda s,n:n['automatic'] and not n['armed'])
        put(ps+'usb/online',1);put(ps+'battery/status','Charging');wait(lambda s,n:n['armed']==7)
        put('config.conf',cfg.replace('DRY_RUN=0','DRY_RUN=1'));wait(lambda s,n:n['automatic'] and not n['armed'])
        put('config.conf',cfg);wait(lambda s,n:n['armed']==7)
        put(ps+'battery/temp','bad');wait(lambda s,n:s['state']=='sensor_missing' and n['automatic'])
        put(ps+'battery/temp',300);wait(lambda s,n:n.get('armed')==7)
        put('mock_ota','PJX110_15.0.0.860(CN01)');restart();wait(lambda s,n:n['ready'] and not n['automatic'] and not n['armed'])
        put('mock_ota','PJX110_15.0.0.861(CN01)');restart();wait(lambda s,n:n['armed']==7)
        put(ps+'usb/online',0);put(ps+'battery/status','Discharging');wait(lambda s,n:n['automatic'] and not n['armed'])
        auto(0);wait(lambda s,n:not n['automatic']);assert not (run/'pjx110.policy0').exists()
        put(ps+'usb/online',1);put(ps+'battery/status','Charging');restart();wait(lambda s,n:n['available']==7 and not n['armed'])
        print('PASS: persistent firmware opt-in, session mA, stop reset, reconnect, dry run, OTA isolation and unplugged revoke')
        put(op+'battery/slow_chg_en','10,8,1,900');put(op+'common/chg_up_limit','bad')
        wait(lambda s,n:n['available']==1 and n['unreadable']==4 and n['incompatible']==2)
        put(op+'battery/slow_chg_en','0,0,0,0');put(op+'common/chg_up_limit','0,80,0,75,0');put(op+'common/plc','status=37')
        print('PASS: .861 observed readings, consent-only MMI stop and restore; malformed limits and unknown PLC locked')
        put('mock_display','PJX110_15.0.0.860(CN01)');restart()
        wait(lambda s,n:not n['ready'] and not s['oplus']['firmware'])
        put('mock_ota','PJX110_15.0.0.860(CN01)')
        def encode(types,strings):
            return struct.pack('<6I',0x1eb9f,24,0,len(types),len(types),len(strings))+types+strings
        btf.write_bytes(encode(t+t,names));restart();wait(lambda s,n:n['available']==7 and not n['plc_enum'])
        # A split module's strings begin after the base table (one NUL here).
        btf.write_bytes(encode(struct.pack('<III',0,2<<24,0),b'\0'))
        mod=btf.with_name('oplus_chg');mod.write_bytes(encode(t,names[1:]))
        restart();wait(lambda s,n:n['available']==15 and n['plc_enum'])
        mod.with_name('oplus_chg_v2').write_bytes(encode(t.replace(struct.pack('<I',41),struct.pack('<I',42)),names[1:]))
        restart();wait(lambda s,n:n['available']==7 and not n['plc_enum'])
        print('PASS: conflicting build IDs lock controls; split, duplicate and inconsistent kernel enums')
        put('runtime/pjx110.lease0',f'v1 {boot.replace("1","2")} 0 1 0');put(op+'battery/mmi_charging_enable',0)
        restart();wait(lambda s,n:n['blocked']==1 and n['result']=='stale_journal')
        assert not journal.exists() and mmi.read_text().strip()=='0' and not (run/'pjx110.control0').exists()
        assert boot not in (run/'status.json').read_text()
        print('PASS: prior-boot lease quarantined without lifting an external MMI vote')
    finally:
        if proc.poll() is None:proc.terminate();proc.wait(timeout=6)
