/* PJX110. No arbitrary node paths or commands: send only bounded local requests. */
'use strict';
window.mountOplus = function ({getStatus, grid, exec, moddir, version, schedule, nativeRequest, openDiagnostics}) {
  const $ = k => document.getElementById(k);
  const id = k => $('op-' + k);
  const field = (n, scale=1, unit='') => Number.isSafeInteger(n) && n >= 0 ? (n / scale) + unit : '—';
  const reference = 'PJX110_15.0.0.860(CN01)', observed = 'PJX110_15.0.0.861(CN01)';
  const age = s => Date.now() - s.ts * 1000;
  const lifetime = s => s.source === 'wired' ? 15000 : 60000;
  const backendOK = s => s.hal?.backend === 'oplus:pjx110:monitor' ?
    s.hal.caps_mask === 0 && s.auto_dry_run === true && s.effective_dry_run === true :
    s.hal?.backend === 'oplus:pjx110:experimental' && s.oplus?.native?.ready === true &&
    s.oplus.native.armed > 0 && s.hal.caps_mask === (64 | (s.oplus.native.armed & 1 ? 16 : 0)) &&
    s.auto_dry_run === false && s.effective_dry_run === false;
  const live = s => s?.device === 'OP5D06L1' && s.model === 'PJX110' && s.version === version &&
    backendOK(s) && s.oplus?.matched === true &&
    s.running === true && s.sample_valid === true &&
    Number.isSafeInteger(s.pid) && s.pid > 0 && s.current_valid === false && s.state !== 'sensor_missing' &&
    !document.hidden && Number.isSafeInteger(s.ts) && age(s) >= 0 && age(s) < lifetime(s);
  const revokeOnly = s => s?.running === true && s.sample_valid === false && s.state==='sensor_missing' &&
    s.device==='OP5D06L1' && s.model==='PJX110' && s.version===version && backendOK(s) &&
    (s.oplus?.native?.automatic || s.oplus?.native?.held) && Number.isSafeInteger(s.pid) && s.pid>0 &&
    !document.hidden && Number.isSafeInteger(s.ts) && age(s)>=0 && age(s)<15000;
  const stateNames = {1:'充电',2:'已满',4:'未充电',8:'放电',16:'未知'};
  const clock = ts => new Date(ts * 1000).toTimeString().slice(0,8);
  let seq = 0, pid, busy = false, timer, pending, notice = '', hero = false;

  function clearDisplay() {
    clearTimeout(timer);
    if (hero) {
      $('m-power-label').textContent = '电池净功率';
      $('m-curr-label').textContent = '电池电流';
      // app.js has already rendered the next device, if any.
      const s = getStatus();
      if (!s || s.hal?.backend?.startsWith('oplus:pjx110:')) {
        $('m-power').textContent = $('m-curr').textContent = '—';
        $('charge-mark').hidden = true;
      }
      hero = false;
    }
    id('card').hidden = id('panel').hidden = true;
    id('mean').textContent = id('charge').textContent = '—';
    id('detail').textContent = id('values').textContent = id('notice').textContent = '';
    id('auto').textContent = id('watch').textContent = '';
    id('advanced').open = false;
    resetControls();
    id('compare').hidden = id('times').hidden = true;
    id('rows').textContent = id('times').textContent = id('result').textContent = '';
  }
  function invalidate() {
    clearDisplay();
    ++seq; pid = null; pending = null; busy = false; notice = '';
    id('extra-values').textContent = '';
    id('extra-note').textContent = '仅按固定清单读取，不包含在适配报告中。';
  }
  function renderMeter(s) {
    const o = s.oplus, raw = s.raw_current;
    const readable = o.raw_valid === true && Number.isSafeInteger(raw) && Math.abs(raw) <= 50000000;
    const wired = s.source === 'wired' && o.usb_online === 1;
    const canEstimate = wired && s.battery_status === 'Charging' && readable && raw <= -100 && raw >= -15000 &&
      o.stable === 4 && o.estimate_ma === -2 * raw && ['sampling','consistent'].includes(o.check);
    const consistent = canEstimate && o.check === 'consistent' && Number.isSafeInteger(o.average_ma) &&
      o.average_ma > 0 && o.average_ma <= 30000 && o.window_sec >= 88 && o.window_sec <= 104;
    const notes = {
      consistent:'两段比例相符', sampling:'核对中', settling:'等待读数稳定', no_counter:'电量计不可用',
      interrupted:'采样中断', inconclusive:'比例未确认', idle:'仅原值'
    };
    const phase = !wired ? '仅原值' : notes[o.check] || '仅原值';
    id('card').hidden = id('panel').hidden = false;
    hero = true;
    $('m-power-label').textContent = '等效电流估算';
    $('m-power').textContent = canEstimate ? '≈ ' + (o.estimate_ma / 1000).toFixed(2) + ' A' : '—';
    $('m-curr-label').textContent = '电流原值';
    $('m-curr').textContent = readable ? String(raw) : '—';
    $('charge-mark').hidden = !canEstimate;
    id('phase').textContent = id('summary').textContent = phase;
    id('phase').className = 'badge' + (consistent ? ' ok' : o.check === 'inconclusive' ? ' warn' : '');
    id('charge').textContent = field(o.counter_uah, 1000, ' mAh');
    id('mean-label').textContent = consistent ? `最近 ${o.window_sec} 秒平均` : '区间平均';
    id('mean').textContent = consistent ? (o.average_ma/1000).toFixed(2) + ' A' : '—';
    id('detail').textContent = canEstimate ? '按电流原值绝对值 × 2 估算，不是 USB 电流，不换算功率。' +
      (consistent ? '区间平均由电量计增量计算。' : `本次核对已采 ${o.window_sec} 秒，约 90 秒后显示区间平均。`) :
      !wired ? '仅在 USB 在线且电池稳定充入时估算。放电或无线充电不套用倍率。' :
      !readable ? '暂时读不到电流节点，等待新样本。' :
      o.poll_sec > 8 ? '采样间隔过长，不做电量计核对。' :
      o.check === 'settling' ? `稳定充入 ${o.stable}/4 次。插线过渡读数不计入核对。` :
      o.check === 'interrupted' ? '电量计回落或采样间隔异常，已丢弃本段。' :
      o.check === 'inconclusive' ? '电量计变化不足或与原值比例不符，暂停估算，自动重新核对。' :
      o.check === 'no_counter' ? '缺少可靠电量计读数，暂不估算。' : '当前状态或电流不在已验证的有线估算范围内。';
    const toggle = n => n === 1 ? '开' : n === 0 ? '关' : '—';
    const plc = Number.isInteger(o.plc_status) && o.plc_status >= 0 ? `status=${o.plc_status}` : '未上报';
    const superVooc = wired && o.fast === 1 && o.protocol_type === 2 && o.fast_type === 106;
    const w = o.watch;
    const watching = wired && Number.isInteger(o.plc_status) && o.plc_status >= 0 && w?.samples > 0;
    const info = !wired ? '接入有线充电器后自动核对，无需运行脚本。' :
      !watching ? 'PLC 暂无可用读数，其他项目独立核对。' :
      o.poll_sec > 8 ? '当前轮询间隔超过 8 秒，仅显示 PLC 单次读数。' :
      w.changes > 0 ? `PLC 回读变化 ${w.changes} 次，最近 ${w.previous} → ${o.plc_status}（${w.soc}% · ${(w.temp/10).toFixed(1)} °C）。` :
      `连续 ${w.samples} 次 PLC 回读为 ${o.plc_status}，未观察到变化。`;
    id('auto').textContent = !wired ? info :
      (superVooc ? '符合 SuperVOOC 特征' : '有线充电监测') + ' · ' + (watching ? `PLC ${o.plc_status}` : 'PLC 未上报');
    id('watch').textContent = info + '\n无需切换旁路或提交报告。断线或读数中断后重新统计。';
    const fw = /^PJX110_15\.0\.0\.\d{1,4}(?:\(CN01\))?$/.test(o.firmware) ? o.firmware : '未识别';
    grid('op-values', [
      ['系统版本', fw], ['参考版本比对', fw === reference ? '版本号一致' : fw === observed ? '.861 · 实验兼容' : '未匹配'],
      ['VOOC 充电标志', field(o.vooc_charging)], ['适配器标称能力回读', o.adapter_mw > 0 ? field(o.adapter_mw,1000,' W') : '—'],
      ['芯片 SOC', field(o.chip_soc,1,'%')],
      ['PLC 状态回读', plc], ['PLC 协议 / 驱动', o.plc_protocol || '—'],
      ['原生慢充设置', o.slow_enable === 1 ? `开 · ${o.slow_pct}% / ${o.slow_watt} W` : toggle(o.slow_enable)],
      ['慢充限制原值', field(o.slow_limit)], ['原生电量上限设置', o.soc_enable === 1 ? `${o.soc_limit}%` : toggle(o.soc_enable)],
      ['回充设置', o.soc_enable === 1 ? field(o.soc_recharge,1,'%') : '—'],
      ['电池状态', s.battery_status || '—'], ['电流节点原值', readable ? String(raw) : '—'],
      ['电量计', field(o.counter_uah, 1, ' μAh')], ['剩余 / 满容量原值', `${field(o.rm)} / ${field(o.fcc)}`],
      ['USB 在线', field(o.usb_online)], ['USB 电压', field(o.usb_uv, 1000000, ' V')],
      ['USB 电流', field(o.usb_ua, 1000, ' mA')], ['USB 输入上限回读', field(o.limit_ua,1000,' mA')],
      ['快充标志', wired && o.fast === 1 ? '已置位（1）' : field(o.fast)], ['fast_chg_type',field(o.fast_type)],
      ['cool_down',field(o.cool_down)], ['MMI 原值',field(o.mmi)], ['otg_online',field(o.otg)], ['USB 状态码',field(o.usb_status)],
      ['原厂协议码', superVooc ?
        '2 · 符合 SuperVOOC 特征' : field(o.protocol_type)], ['旁路候选 · 电池', field(o.bypass_battery)],
      ['旁路候选 · 厂商',field(o.bypass_vendor)], ['旁路候选 · 公共',field(o.bypass_common)]
    ]);
    id('notice').textContent = (wired && o.usb_ua === 0 && s.battery_status === 'Charging' ?
      'USB 电流为 0，电池仍报告充电中，可能未上报。' : '') + '适配器标称能力不是实时功率。PLC 协议可能是默认值，状态码不代表实际供电路径。— 表示不可用。';
  }
  const bits = [['stop',1,'MMI'],['slow',2,'慢充'],['soc',4,'上限'],['plc',8,'PLC']];
  const names = mask => bits.filter(([,b]) => mask & b).map(([, ,name]) => name).join('、') || '无';
  let waiting = 0, nativeNote = '';
  function resetControls() {
    waiting = 0; nativeNote = '';
    id('control').hidden = true; id('options').open = false;
    id('consent').checked = false;
  }
  function renderControls(s) {
    const o = s.oplus, n = o.native;
    id('control').hidden = !n;
    if (!n) return;
    if (waiting && n.ack === waiting) { waiting=0; nativeNote=''; }
    if (waiting && Date.now()/1000-waiting > 16) { waiting=0; nativeNote='未收到确认，请检查当前状态。'; }
    const active = !!(n.armed || n.held), wired = s.source==='wired' && o.usb_online===1;
    const supported = o.firmware===reference || o.firmware===observed;
    const ready = n.ready && supported && wired && !s.dry_run_config && !n.automatic && !active && s.op_comparison?.state!=='running';
    const status = {disable_failed:'无法清除偏好，请重试，重启后可能重新启用',locked:'已锁定',idle:'未启用',armed:'等待策略触发',readback:'请求值已回读，实际效果未验证',confirming:'等待原厂回读',
      rejected:'请求未通过检查',write_failed:'系统拒绝写入，已退让',unreadable:'读数中断，已暂停',conflict:'系统状态改变，停止争用',
      restored:'已回读原设置',disabled_only:'慢充已关闭，出厂零参数无法原样写回',restore_pending:'恢复待确认，请核对系统设置',
      journal_error:'无法保存恢复记录，已拒绝写入',stale_journal:'恢复记录不匹配，已隔离相应项目'};
    const available = n.available & (n.plc_enum ? 15 : 7) & ~(n.checking | n.unreadable | n.incompatible | n.readonly | n.blocked);
    const gate = !supported ? '固件未匹配，仅支持 PJX110 Android 15 的 .860 / .861 (CN01)。' :
      !n.ready ? '固件已匹配，但本机运行环境检查未通过。' :
      active ? `可用接口：${names(n.armed)}。已请求：${names(n.held)}。` :
      !wired ? '请接入有线充电器，连接后自动核对接口。' : s.dry_run_config ? '全局试运行已开启，禁止写入。' :
      o.poll_sec>5 ? '采样间隔需为 1–5 秒。' : s.op_comparison?.state==='running' ? '手动对照期间不可启用。' :
      !o.raw_valid ? '电池电流读数无效。' : o.usb_status!==0 ? 'USB 状态异常或不可读。' :
      o.mmi!==1 ? '系统已禁止充电或 MMI 不可读。' : s.soc<5 ? '电量低于 5%。' :
      s.temp_c<5 || s.temp_c>=s.hard_cutoff_c ? '温度不在允许申请范围。' :
      `可用接口：${names(available)}。`;
    const lines = [gate];
    id('mode').textContent = n.automatic ? (n.armed ? '自动' : '已启用 · 暂停') : active ? '待释放' : '未启用';
    id('mode').className = 'badge' + (n.automatic && n.armed ? ' ok' : '');
    const limit = n.policy_ma > 0 ? `策略 ${n.policy_ma} mA` : '';
    const req = n.held & 2 && n.watt > 0 && n.vote_ma > 0 ?
      `请求 ${n.watt} W 档 · 名义投票 ${n.vote_ma} mA` : '';
    id('step').textContent = [limit, req,
      req && n.policy_ma < 1500 && '低于原厂下限，无法按目标限流',
      req && n.watt===100 && '已到适配最高档',
      req && `驱动限制回读 ${field(o.slow_limit)}（非实测电流）`,
      s.limit_result==='no_svooc' && '未确认 SuperVOOC，不下发档位',
      n.armed && !(n.armed&2) && '当前不能调流',
      s.applied_bypass && 'PLC 状态已回读，不代表电池隔离'].filter(Boolean).join(' · ');
    if (o.firmware===observed && n.ready) lines.push('.861 实验兼容 · 未验证实机写入效果。');
    if ((ready || active || n.automatic) && n.checking) lines.push(`等待连续两次读数一致：${names(n.checking)}。`);
    if ((ready || active || n.automatic) && n.readonly) lines.push(`无写入权限：${names(n.readonly)}。`);
    if ((ready || active || n.automatic) && n.unreadable) lines.push(`读数缺失、格式不符或状态不允许：${names(n.unreadable)}。`);
    if ((ready || active || n.automatic) && n.incompatible) lines.push(`已有系统设置或原值不适合恢复：${names(n.incompatible)}。`);
    if (n.ready && !n.plc_enum) lines.push('未核实内核 PLC 状态定义，旁路已锁定。');
    if (n.blocked) lines.push(`已退让：${names(n.blocked)}。`);
    if (n.slow_disabled_only && n.result!=='disabled_only') lines.push('此前慢充只恢复为关闭，出厂零参数无法原样写回。');
    id('guard').textContent = lines.join('\n');
    id('feedback').textContent = nativeNote || (n.result==='idle' ? (n.automatic ? '等待连接及接口检查' : '') : status[n.result] || '仅观察');
    id('feedback').hidden = !id('feedback').textContent;
    id('options').hidden = !ready || !available;
    id('release').hidden = !active && !n.automatic && n.result!=='disable_failed';
    id('release').disabled = busy || !!waiting;
    if (!ready || !available) { id('consent').checked=false; id('options').open=false; }
    id('arm').disabled = !ready || !available || busy || !!waiting || !id('consent').checked;
  }
  async function control(release) {
    const s=getStatus(); if (!(live(s) || (release && revokeOnly(s))) || busy || waiting || !s.oplus.native) return;
    if (live(s)) renderControls(s);
    const button=id(release?'release':'arm'); if (button.disabled || button.hidden || (!release && id('options').hidden)) return;
    const token=++seq, now=Math.floor(Date.now()/1000), stamp=now===s.oplus.native.ack ? now+1 : now;
    busy=true;waiting=stamp;nativeNote='正在等待本机守护进程确认…';id('consent').checked=false;
    if (live(s)) update(); else id('release').disabled=true;
    try {
      const result=await nativeRequest(s.pid,stamp,release?0:1);
      if (token!==seq) return;
      if (result.errno) throw Error();
    } catch { if (token===seq) {waiting=0;nativeNote='请求未确认，请核对状态后再操作。';} }
    finally { if (token===seq) {busy=false;update();} }
  }
  id('consent').addEventListener('change',()=>{
    const s=getStatus(); if (live(s)) renderControls(s);
  });
  id('arm').addEventListener('click',()=>control(false));
  id('release').addEventListener('click',()=>control(true));
  function renderComparison(s) {
    const t = s.op_comparison, o = s.oplus;
    const running = t?.state === 'running';
    if (pending && (pending.on ? t?.on === pending.on : !t)) { pending = null; notice = ''; }
    if (pending && Date.now() >= pending.expires) {
      pending = null; notice = '未收到守护进程确认。请勿按旧时间表操作，等待刷新。';
    }
    const ready = !s.oplus.native?.automatic && !s.oplus.native?.armed && !s.oplus.native?.held && s.source === 'wired' && o.usb_online === 1 && o.raw_valid && o.poll_sec > 0 && o.poll_sec <= 5;
    id('schedule').disabled = busy || !!pending || (!ready && !t);
    id('schedule').textContent = pending ? '等待守护进程确认…' : running ? '取消本次对照' : t ? '清除本次结果' : '生成对照时间表';
    id('times').hidden = !running;
    id('times').textContent = running ? `开始时保持旁路关闭，切回游戏\n${clock(t.on)}　手动开\n${clock(t.on+45)}　手动关\n${clock(t.on+93)}　回到这里查看结果` : '';
    id('compare').hidden = true;
    id('rows').textContent = '';
    let text = !ready ? '需要 USB 在线、电流原值可用，且轮询间隔不超过 5 秒。' : '只在本机比较三段样本；不会自动开启旁路。';
    if (running) text = '请按手机时间切换，保持同一场景，不要重启或重新探测。操作完请恢复原设置。';
    else if (t?.state === 'complete' && t.phases?.length === 3 && t.phases.every(p=>p.n>=5 && p.sec>=20)) {
      const add = (label, get) => {
        const tr = document.createElement('tr');
        for (const value of [label, ...t.phases.map(get)]) {
          const td = document.createElement('td'); td.textContent = String(value); tr.appendChild(td);
        }
        id('rows').appendChild(tr);
      };
      const code = n => n === -2 ? '变化' : field(n);
      add('电池状态', p => stateNames[p.states] || '变化');
      add('电流原值', p => p.raw);
      add('增量 μAh', p => p.delta_uah == null ? '—' : (p.delta_uah > 0 ? '+' : '') + p.delta_uah);
      add('采样秒数', p => p.sec);
      add('末次电量', p => p.soc + '%');
      add('末温 °C', p => (p.temp/10).toFixed(1));
      add('PLC 状态', p => code(p.plc_status));
      add('cool_down', p => code(p.cool)); add('快充码', p => code(p.type));
      add('PLC 协议', p => p.plc_protocol === 'mixed' ? '变化' : p.plc_protocol?.replace('[','\n[') || '—');
      for (const [k,label] of [['bypass_battery','电池候选'], ['bypass_vendor','厂商候选'], ['bypass_common','公共候选']]) {
        if (t.phases.some(p => p[k] === -2 || p[k] >= 0)) add(label, p => code(p[k]));
      }
      id('compare').hidden = false;
      const unchanged = t.phases.every(p => Number.isInteger(p.plc_status) && p.plc_status >= 0 &&
        p.plc_status === t.phases[0].plc_status);
      text = (unchanged ? '三段 PLC 回读相同，采样窗口内未观察到状态切换。' : '') +
        '关 / 开 / 关为计划标签，无法确认实际切换。电流取中位原值，增量须结合秒数比较。此表不判定供电路径。结果约保留 10 分钟。';
    } else if (t) text = (t.state === 'disconnected' ? 'USB 或电池读数中断。' : '时钟变化、采样停顿或数据不足。') + '对照无效，请恢复原设置。';
    id('result').textContent = notice || text;
  }
  function update() {
    const s = getStatus();
    if (revokeOnly(s)) {
      invalidate();
      id('control').hidden = id('release').hidden = id('release').disabled = false;
      id('options').hidden = true;
      id('mode').textContent = '已暂停'; id('step').textContent = '';
      id('guard').textContent = '采样中断，暂不接管。可停用自动策略。';
      id('feedback').hidden = !s.oplus.native.held;
      id('feedback').textContent = s.oplus.native.held ? '恢复待确认，请核对系统设置' : '';
      timer = setTimeout(()=>{if (!revokeOnly(getStatus())) invalidate();}, Math.max(1,15000-age(s)));
      return;
    }
    if (!live(s)) { invalidate(); return; }
    if (pid !== s.pid) { invalidate(); pid = s.pid; }
    clearTimeout(timer);
    renderMeter(s);
    renderComparison(s);
    renderControls(s);
    id('extra').disabled = busy;
    timer = setTimeout(() => { if (!live(getStatus())) invalidate(); }, Math.max(1, lifetime(s)-age(s)));
  }
  id('open').addEventListener('click', async () => {
    if (live(getStatus()) && await openDiagnostics()) {
      id('panel').open = true;
      id('panel').scrollIntoView?.({block:'start'});
    }
  });
  id('schedule').addEventListener('click', async () => {
    update(); const s = getStatus();
    if (!live(s) || busy || id('schedule').disabled) return;
    const on = s.op_comparison ? 0 : Math.ceil((Date.now()/1000 + 55)/15)*15;
    const token = ++seq;
    busy = true; notice = '正在提交本机对照请求…'; update();
    try {
      const result = await schedule(s.pid,on);
      if (token !== seq) return;
      if (result.errno) throw Error();
      pending = {on, expires:Date.now()+15000}; notice = '等时间表确认后再切换，未确认请勿操作。';
    } catch { if (token === seq) notice = '未能确认请求。请等待刷新，先不要切换。'; }
    finally { if (token === seq) { busy = false; update(); } }
  });
  id('extra').addEventListener('click', async () => {
    update(); if (busy || !live(getStatus())) return;
    const token = ++seq;
    busy = true; update(); id('extra-values').textContent = '';
    id('extra-note').textContent = '正在本机读取…';
    try {
      const r = await exec(`timeout 10 sh '${moddir}/device-catalog.sh' oplus-extra`);
      update(); if (token !== seq) return;
      const lines = r.stdout.trimEnd().split(/\r?\n/);
      if (r.errno || lines.pop() !== '.' || lines.length > 13) throw Error();
      const pairs = lines.map(line => {
        const m = /^(battery|usb|common)\/([a-z_]{2,28})\t(wbit|ro|unknown)\t(\?|-?\d{1,10})$/.exec(line);
        if (!m) throw Error();
        return [m[1] + '/' + m[2], m[4]];
      });
      grid('op-extra-values', pairs);
      id('extra-note').textContent = pairs.length ? '本次快照 · 仅显示原值，不随报告上传。' : '本次未发现额外项目。';
    } catch { if (token === seq) id('extra-note').textContent = '读取失败或超时，可以重试。'; }
    finally { if (token === seq) { busy = false; update(); } }
  });
  document.addEventListener('visibilitychange', () => { if (document.hidden) invalidate(); });
  window.addEventListener?.('pagehide', invalidate);
  return {update};
};
