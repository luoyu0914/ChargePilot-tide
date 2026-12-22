/* No remote code, profile download or settings writes. Only a user gesture can
 * request a list of public records. A device code alone never proves a match. */
(function () {
  'use strict';
  const candidates = new Set((window.tideCandidates || []).map(pair => JSON.stringify(pair)));
  const candidate = s => candidates.has(JSON.stringify([deviceCode(s),s?.model]));
  const features = {wired:'有线限流', wireless:'无线限流', stop:'停充', bypass:'真旁路'};
  const descriptions = {configured:'有配置，待验证', verified:'实测支持', unsupported:'确认不支持', unknown:'待确认'};
  const grades = ['', '已识别', '部分验证', '完整验证'];
  const clean = (v, max=80) => typeof v === 'string' && v.trim() && v.length <= max &&
    !/[\x00-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069]/.test(v) ? v.trim() : null;
  function deviceCode(s) {
    const code = s?.device;
    return typeof code === 'string' && /^[a-zA-Z0-9_][a-zA-Z0-9_.-]{0,62}$/.test(code) &&
      code !== 'unknown' && !code.includes('..') ? code : null;
  }
  function live(s) {
    const age = Date.now()/1000 - s?.ts;
    return !!(s?.running && s.hal && age >= 0 && age <= 60);
  }
  function recordText(data, code) {
    if (!Array.isArray(data?.items) || !Number.isSafeInteger(data.total) || data.total < 0 ||
        data.offset !== 0 || data.items.length !== Math.min(data.total,10)) throw Error('list');
    return data.items.map(d => {
      const values = Object.keys(features).map(k => d[k]);
      if (d.device !== code || ![1,2,3].includes(d.level) ||
          ![d.brand,d.model,d.system,d.kernel].every(v => clean(v)) ||
          values.some(v => typeof v !== 'string' || !Object.prototype.hasOwnProperty.call(descriptions,v)) ||
          (d.level >= 2) !== values.includes('verified') ||
          (d.level === 3 && values.some(v => v !== 'unsupported' && v !== 'verified'))) throw Error('record');
      return [`${d.brand} · ${d.model} · L${d.level} ${grades[d.level]}`,
        `${d.system} · 内核 ${d.kernel}`,
        ...Object.entries(features).map(([k,label]) => label+'：'+descriptions[d[k]])].join('\n');
    });
  }
  const scenes = {none:'未插电', wired:'有线', wireless:'无线'};
  function parseSample(r) {
    if (r.errno !== 0 || typeof r.stdout !== 'string' || r.stdout.length > 16384) throw Error('read');
    const rows = r.stdout.trimEnd().split(/\r?\n/);
    if (rows.pop() !== '.' || !rows.length || rows.length > 160) throw Error('incomplete');
    const values = {};
    for (const line of rows) {
      const [name,mode,raw,extra] = line.split('\t');
      if (!/^(battery|usb|ac|wireless|main|bms|charger|dc|mca|xm|oplus|vivo|samsung|pixel|huawei)\/[a-z_]{2,40}$/.test(name) ||
          name in values || !['wbit','ro','unknown'].includes(mode) || extra !== undefined ||
          typeof raw !== 'string' || !/^(\?|-?\d{1,10}|Charging|Discharging|Not charging|Full|Unknown)$/.test(raw)) throw Error('bad row');
      values[name] = [mode,raw];
    }
    return values;
  }
  function sceneEvidence(scene, values) {
    const online = name => values[name+'/online']?.[1];
    const usb = online('usb'), ac = online('ac'), wireless = online('wireless');
    const wired = usb === '1' || ac === '1';
    if (scene === 'none') {
      if (wired || wireless === '1' || values['battery/status']?.[1] === 'Charging') return 'conflict';
      return usb === '0' && wireless === '0' ? 'consistent' : 'missing';
    }
    if (scene === 'wireless') {
      if (usb === '1' || wireless === '0') return 'conflict';
      return wireless === '1' ? 'consistent' : 'missing';
    }
    if (wireless === '1' || (usb === '0' && ac === '0')) return 'conflict';
    return wired ? 'consistent' : 'missing';
  }
  // Compare identical paths from this page only, never merge MCA aliases.
  function wiredPair({none, wired}) {
    if (!wired) return '有线核对：请在电池实际充入时采集有线场景。';
    if (wired['battery/status']?.[1] !== 'Charging')
      return '有线核对：未确认电池正在充入，满电或暂停时请稍后重采。';
    if (!none) return '有线核对：还缺未插电样本，请拔线后等待状态稳定再采集。';
    if (sceneEvidence('none', none) !== 'consistent' || wired['usb/online']?.[1] !== '1' ||
        wired['wireless/online']?.[1] !== '0') return '有线核对：供电信号不足，不能确认纯有线场景。';
    const paths = ['mca/wired_chg_curr','xm/wired_chg_curr','battery/constant_charge_current',
      'battery/constant_charge_current_max','main/constant_charge_current_max'];
    const rows = [];
    for (const path of paths) {
      const a = none[path]?.[1], b = wired[path]?.[1];
      if (a == null && b == null) continue;
      const note = !/^\d+$/.test(a) || !/^\d+$/.test(b) ? '缺少同路径有效读数' :
        Number(b) === 0 ? '有线时为零，不能用作恢复基线' :
        Number(a) === Number(b) ? '读数未变，不能证明限流有效' : '读数有变化，尚未验证限流和恢复';
      rows.push(`${path}：${a ?? '缺失'} → ${b ?? '缺失'} · ${note}`);
    }
    return '有线核对：' + (rows.length ? '未插电 → 有线（原值）\n' + rows.join('\n') : '未找到可对照的线性限流候选。');
  }
  // Classify only the existing, user-requested snapshot. No new reads or unit guesses.
  function currentEvidence(samples) {
    const types = [
      ['电池侧电流', /^(battery|bms)\/current_now$/],
      ['输入侧电流', /^(usb|ac|wireless|dc)\/current_now$/],
      ['其他电流读数', /^(charger|main)\/current_now$/],
      ['输入限流候选', /\/input_current_limit$/],
      ['电流上限候选', /\/current_max$/],
      ['恒流设置候选', /\/constant_charge_current(_max)?$/],
      ['可能为档位，不按电流换算', /\/charge_control_limit(_max)?$/],
      ['厂商候选，语义待核实', /^(mca|xm|oplus|vivo|samsung|pixel|huawei)\//]
    ];
    const lines = ['仅列原值，单位与正负方向未校准。输入侧和电池侧不能直接比较，权限位不证明控制生效。'];
    if (samples.none || samples.wired) lines.push(wiredPair(samples));
    const battery = row => row?.['battery/current_now']?.[1];
    for (const scene of ['wired','wireless']) {
      const base = samples.none, row = samples[scene];
      if (!row) continue;
      let result;
      if (!base) result = '还缺未插电样本';
      else if (sceneEvidence('none',base) !== 'consistent' || sceneEvidence(scene,row) !== 'consistent')
        result = '在线信号不足，暂不对照';
      else if (![battery(base),battery(row)].every(v => /^-?\d{1,10}$/.test(v)))
        result = '缺少可读的 battery/current_now，不能用输入电流替代';
      else result = `电池侧原值 ${battery(base)} → ${battery(row)}，仅供对照，不推算倍率`;
      lines.push(`未插电 → ${scenes[scene]}：${result}`);
    }
    for (const [scene,label] of Object.entries(scenes)) {
      const values = samples[scene];
      if (!values) continue;
      lines.push('', label+' · '+(sceneEvidence(scene,values)==='consistent' ? '在线信号相符' : '在线信号不足'));
      const rows = Object.entries(values);
      for (const [name,pattern] of types) {
        const found = rows.filter(([key]) => pattern.test(key));
        if (!found.length) continue;
        lines.push(name);
        for (const [key,[mode,raw]] of found) {
          const permission = {wbit:'有写权限位',ro:'只读位',unknown:'权限未知'}[mode];
          lines.push(`${key} = ${raw === '?' ? '不可读' : raw} · ${permission}`);
        }
      }
    }
    return lines.join('\n');
  }
  const alertNames = {limit_mismatch:'连续限流偏差', restore_pending:'恢复未确认',
    restore_yielded:'已让出控制', stop_unconfirmed:'停充未确认', bypass_unconfirmed:'旁路未确认'};
  function alertCodes(s) {
    if (s.oplus?.matched) return [];
    return Object.keys(alertNames).filter(k => k === 'limit_mismatch' ?
      s.limit_mismatch_samples === 3 && s.effective_dry_run === false && s.sample_valid === true : s[k] === true);
  }
  function report(s, info, samples, includeAlerts = false) {
    const h = s.hal;
    const detected = {};
    for (const k of ['wired_curr','wireless_curr','true_bypass','pseudo_bypass','charge_disable','input_suspend','micharge_bypass','micharge_stop'])
      detected[k] = typeof h[k] === 'boolean' ? h[k] : null;
    // Exclude arbitrary override paths and values. Never spread a status/config object.
    const nodes = {};
    if (!String(h.backend).startsWith('override')) {
      for (const k of ['wired','wireless','stop','bypass']) {
        const path = clean(h[k+'_node'],256);
        if (path && /^\/sys\/[a-zA-Z0-9_./:-]+$/.test(path) && !path.includes('..')) nodes[k] = path;
      }
    }
    const alerts = includeAlerts ? alertCodes(s) : [];
    return {schema:alerts.length ? 'tide.compat/4' : 'tide.compat/3', ...(alerts.length ? {alerts} : {}), samples, device:deviceCode(s), model:clean(s.model),
      brand:info.brand, platform:info.platform, android:info.android, kernel:info.kernel,
      daemon:clean(s.version), backend:clean(h.backend), local_profile:clean(h.profile),
      observe_only:s.effective_dry_run === true, detected, nodes};
  }
  function mount({getStatus, exec, save, grid, moddir}) {
    const id = k => document.getElementById('compat-'+k);
    const group = document.getElementById('group-compat');
    const script = "sh '"+moddir+"/device-catalog.sh' ";
    let info = {}, fetchingInfo, lastKey, sequence = 0, busy = false, saving = false;
    let samples = {}, sampling = false, sampleKey, epoch = 0;
    let alertKey = '', reviewed = null;
    function invalidatePreview() {
      reviewed = null;
      id('json').hidden = true; id('json').textContent = ''; id('saved').textContent = '';
    }
    function resetSamples() {
      id('alerts').checked = false;
      ++epoch; samples = {}; sampling = false; invalidatePreview();
      id('evidence').textContent = ''; id('evidence-box').hidden = true;
      id('progress').textContent = '尚未采集。可先导出基础报告。';
    }
    function readInfo() {
      if (!fetchingInfo) fetchingInfo = Promise.resolve().then(() => exec(script+'info')).then(r => {
        const parts = r.stdout.split(/\r?\n/);
        if (r.errno || parts[4] !== '.') throw Error('info');
        const [brand,platform,android,kernel] = parts.slice(0,4).map(v => clean(v));
        info = {brand,platform,android,kernel};
      }).catch(() => { fetchingInfo = null; });
      return fetchingInfo;
    }
    function update() {
      const s = getStatus(), h = s?.hal, code = deviceCode(s), ready = live(s);
      if (ready) {
        const identity = JSON.stringify([code,s.model,s.pid,h.backend,s.effective_dry_run]);
        if (identity !== sampleKey) { resetSamples(); sampleKey = identity; }
      }
      if (!ready && reviewed) invalidatePreview();
      const codes = ready ? alertCodes(s) : [];
      const nextKey = codes.join(',');
      if (alertKey !== nextKey) {
        alertKey = nextKey;
        if (id('alerts').checked) invalidatePreview();
        id('alerts').checked = false;
      }
      id('alerts').disabled = !codes.length || saving || sampling;
      id('alert-note').textContent = codes.length ?
        codes.map(k=>alertNames[k]).join('、')+'。勾选后先预览，再保存新版报告。仅新增类别，不附加日志或原始读数。旧版提交页不支持时请取消勾选。' : '当前无可附带的异常类别。';
      const key = JSON.stringify([code,s?.model,s?.pid,ready]);
      if (lastKey !== key) {
        lastKey = key; ++sequence; busy = false;
        id('result').textContent = ''; id('records').textContent = '';
      }
      id('level').textContent = !ready ? '等待实时状态' : h.profile ? '本地配置' :
        h.backend === 'oplus:pjx110:experimental' ? '一加 · 原生策略' : h.backend === 'oplus:pjx110:monitor' ? '一加 · 仅观察' : h.backend === 'override' ? '手动覆写' : candidate(s) ? '本地候选 · 待验证' : '未匹配配置';
      id('query').disabled = !ready || !code || busy;
      const canSample = ready && s.effective_dry_run === true && s.sample_valid !== false && s.state !== 'sensor_missing';
      id('sample').disabled = !canSample || saving || sampling;
      id('evidence-box').hidden = !canSample || !Object.keys(samples).length;
      id('scene').disabled = sampling;
      const sampleCount = Object.keys(samples).length;
      id('report-privacy').textContent = !ready ? '等待实时状态，暂不能保存报告。' :
        '仅保存到本机，不自动上传。包含机型、系统版本、接口信息' +
        (sampleCount ? `和 ${sampleCount} 个场景的原始读数及权限位` : '，不含场景样本') +
        (id('alerts').checked ? '，附带所选异常类别。' : '，不附带异常类别。') +
        '不含应用名单或运行日志。提交前请核对预览。';
      id('preview').disabled = !ready || saving || sampling;
      id('export').disabled = id('preview').disabled || (id('alerts').checked && !reviewed);
      if (!group.open) return;
      grid('compat-local', ready ? [['品牌 / 型号',[info.brand,s.model].filter(Boolean).join(' · ')],['设备代号',code],
        ['平台',info.platform],['Android / 内核',[info.android,info.kernel].filter(Boolean).join(' · ') || '—'],
        ['本地后端',h.backend],['当前模式',s.effective_dry_run ? '仅观察' : '控制已启用']] : []);
      id('policy').textContent = !ready ? '请等待守护进程更新，暂不使用历史状态。' :
        h.backend === 'oplus:pjx110:experimental' ? '原厂请求由本机策略管理，实机效果待验证。' :
        h.backend === 'oplus:pjx110:monitor' ? '已匹配一加 PJX110，当前仅观察。自动策略及各接口状态见概览。' :
        candidate(s) && s.unverified_device ? '已匹配本地候选，尚未验证限流通道，强制仅观察。请在未插电和有线充电时各采集一次。' :
        s.unverified_device ? '未匹配本地配置，已强制仅观察。机型库记录不能解锁硬件控制。' :
        '实际探测结果见下方「设备与 HAL 能力」。探测到接口不代表已实测。';
      if (ready && h.backend === 'auto:xiaomi_mca' && s.unverified_device && s.effective_dry_run) {
        const note = new Map([
          ['waiting','请接入有线充电器，等待电池实际充入。'],
          ['source','需确认 USB 在线且无线离线，请检查供电信号。'],
          ['invalid','节点不可读、格式异常或权限变化，请重新探测。'],
          ['conflict','两次读取或不同路径的原值不一致，请等待读数稳定。'],
          ['range','原值为零或超出候选范围，不作为恢复基线。'],
          ['sampling','正在核对同一节点的连续读数。'],
          ['consistent','同一节点连续 3 次原值一致。尚未验证单位、限流效果和退出恢复。']
        ]).get(h.mca_check);
        if (note) id('policy').textContent += ' MCA 有线：' + note;
      }
      id('query').textContent = code && ready ? `查询机型库 · ${code}` : '查询机型库';
    }
    group.addEventListener('toggle', async () => {
      if (group.open) { update(); await readInfo(); update(); }
    });
    id('query').addEventListener('click', async () => {
      update();
      if (id('query').disabled) return;
      const code = deviceCode(getStatus()), seq = ++sequence;
      busy = true; update();
      id('records').textContent = ''; id('result').textContent = '查询中…';
      try {
        const response = await exec(script+'lookup '+code);
        update(); if (seq !== sequence) return;
        if (response.errno !== 0 || response.stdout.length > 32768) throw Error('offline');
        const data = JSON.parse(response.stdout), rows = recordText(data,code);
        id('result').textContent = !rows.length ? '公开库未收录该代号（L0），不代表未上报。' + (candidate(getStatus()) ? '已列为本地候选，尚待验证。' : '可导出报告申请适配。') :
          `同代号共 ${data.total} 条${data.total > 10 ? '，仅展示前 10 条' : ''}。请核对型号、系统与内核；以下等级仅属于库中记录。`;
        for (const text of rows) {
          const block = document.createElement('article'); block.textContent = text; id('records').appendChild(block);
        }
      } catch {
        if (seq === sequence) id('result').textContent = '查询失败。请检查网络或在浏览器访问 tide.luoyi0914.cn 手动查询；本地策略未改变。';
      } finally { if (seq === sequence) { busy = false; update(); } }
    });
    id('clear').addEventListener('click', () => { resetSamples(); update(); });
    id('sample').addEventListener('click', async () => {
      update(); if (id('sample').disabled) return;
      const scene = id('scene').value, token = ++epoch;
      if (!Object.prototype.hasOwnProperty.call(scenes,scene)) return;
      if (getStatus().source !== scene) {
        id('progress').textContent = '所选场景与守护进程状态不符，请等待电源状态稳定。未替换已有样本。';
        return;
      }
      sampling = true; invalidatePreview(); update(); id('progress').textContent = '正在只读采集…';
      try {
        const r = await exec('timeout 12 '+script+'sample');
        update(); if (token !== epoch) return;
        const s = getStatus();
        if (!live(s) || s.effective_dry_run !== true || s.sample_valid === false || s.state === 'sensor_missing') throw Error('state');
        const values = parseSample(r);
        if (s.source !== scene || sceneEvidence(scene, values) === 'conflict' ||
            (s.oplus?.matched && scene !== 'wireless' && values['usb/online']?.[1] !== (scene === 'wired' ? '1' : '0'))) {
          id('progress').textContent = '当前场景与电源读数不符，请等待状态更新并选择实际场景。未替换已有样本。';
          return;
        }
        samples[scene] = values;
        id('evidence').textContent = currentEvidence(samples);
        const extra = Object.keys(values).filter(k => /^(mca|xm|oplus|vivo|samsung|pixel|huawei)\//.test(k)).length;
        id('progress').textContent = '已采集：'+Object.keys(samples).map(k => scenes[k]+' '+Object.keys(samples[k]).length+' 项').join(' · ')
          + (scene === 'wired' && values['battery/status']?.[1] !== 'Charging' ? '。未确认正在充入，建议稍后重采。' : '')
          + (extra ? `。本次包含 ${extra} 个厂商候选项，待验证。` : '。本次仅发现通用项。');
      } catch {
        if (token === epoch) id('progress').textContent = '采集失败或数据不完整，未替换已有样本。';
      } finally { if (token === epoch) { sampling = false; update(); } }
    });
    id('alerts').addEventListener('change', () => { invalidatePreview(); update(); });
    id('preview').addEventListener('click', async () => {
      update(); if (id('preview').disabled) return;
      await readInfo(); update(); if (id('preview').disabled) return;
      reviewed = report(getStatus(),info,samples,id('alerts').checked);
      id('json').textContent = JSON.stringify(reviewed,null,2);
      id('json').hidden = false; update();
    });
    id('export').addEventListener('click', async () => {
      update(); if (id('export').disabled) return;
      if (getStatus().oplus?.matched && !Object.keys(samples).length && !window.confirm('尚未采集场景，报告不包含电源读数。仍要保存基础报告？')) return;
      const approved = id('alerts').checked ? reviewed : null, token = epoch;
      saving = true; update();
      try {
        await readInfo();
        update();
        const s = getStatus();
        if (!live(s) || token !== epoch || (approved && approved !== reviewed)) throw Error('stale');
        const path = '/sdcard/Download/charge_pilot_compat_'+Date.now()+'.json';
        const r = await save(path,JSON.stringify(approved || report(s,info,samples)));
        if (r.errno !== 0) throw Error('save');
        if (approved) { id('alerts').checked = false; invalidatePreview(); }
        id('saved').textContent = '已保存至 '+path+'，未上传。';
      } catch { id('saved').textContent = '导出失败，请检查实时状态和下载目录写入权限。'; }
      finally { saving = false; update(); }
    });
    update();
    return {update};
  }
  window.ChargePilotCompat = {mount};
})();
