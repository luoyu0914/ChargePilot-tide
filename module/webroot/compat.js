/* No remote code, profile download or settings writes. Only a user gesture can
 * request a list of public records. A device code alone never proves a match. */
(function () {
  'use strict';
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
  function report(s, info, samples) {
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
    return {schema:'tide.compat/3', samples, device:deviceCode(s), model:clean(s.model),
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
    function invalidatePreview() {
      id('json').hidden = true; id('json').textContent = ''; id('saved').textContent = '';
    }
    function resetSamples() {
      ++epoch; samples = {}; sampling = false; invalidatePreview();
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
      const key = JSON.stringify([code,s?.model,s?.pid,ready]);
      if (lastKey !== key) {
        lastKey = key; ++sequence; busy = false;
        id('result').textContent = ''; id('records').textContent = '';
      }
      id('level').textContent = !ready ? '等待实时状态' : h.profile ? '本地配置' :
        h.backend === 'oplus:pjx110:experimental' ? '一加 · 原生策略' : h.backend === 'oplus:pjx110:monitor' ? '一加 · 仅观察' : h.backend === 'override' ? '手动覆写' : '未匹配配置';
      id('query').disabled = !ready || !code || busy;
      id('sample').disabled = !ready || !s.effective_dry_run || saving || sampling;
      id('scene').disabled = sampling;
      id('preview').disabled = id('export').disabled = !ready || saving || sampling;
      if (!group.open) return;
      grid('compat-local', ready ? [['品牌 / 型号',[info.brand,s.model].filter(Boolean).join(' · ')],['设备代号',code],
        ['平台',info.platform],['Android / 内核',[info.android,info.kernel].filter(Boolean).join(' · ') || '—'],
        ['本地后端',h.backend],['当前模式',s.effective_dry_run ? '仅观察' : '控制已启用']] : []);
      id('policy').textContent = !ready ? '请等待守护进程更新，暂不使用历史状态。' :
        h.backend === 'oplus:pjx110:experimental' ? '原厂请求由本机策略管理，实机效果待验证。' :
        h.backend === 'oplus:pjx110:monitor' ? '已匹配一加 PJX110，当前仅观察。自动策略及各接口状态见概览。' :
        s.unverified_device ? '未匹配本地配置，已强制仅观察。机型库记录不能解锁硬件控制。' :
        '实际探测结果见下方「设备与 HAL 能力」。探测到接口不代表已实测。';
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
        id('result').textContent = !rows.length ? '未收录该代号（L0）。建议只读观察，或导出报告申请适配。' :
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
      sampling = true; invalidatePreview(); update(); id('progress').textContent = '正在只读采集…';
      try {
        const r = await exec('timeout 12 '+script+'sample');
        update(); if (token !== epoch) return;
        if (!live(getStatus()) || !getStatus().effective_dry_run) throw Error('state');
        const values = parseSample(r);
        if (getStatus().oplus?.matched && (getStatus().source !== scene ||
            (scene !== 'wireless' && values['usb/online']?.[1] !== (scene === 'wired' ? '1' : '0')))) {
          id('progress').textContent = '当前场景与电源读数不符，请等待状态更新并选择实际场景。未替换已有样本。';
          return;
        }
        samples[scene] = values;
        const extra = Object.keys(values).filter(k => /^(mca|xm|oplus|vivo|samsung|pixel|huawei)\//.test(k)).length;
        id('progress').textContent = '已采集：'+Object.keys(samples).map(k => scenes[k]+' '+Object.keys(samples[k]).length+' 项').join(' · ')
          + (extra ? `。本次包含 ${extra} 个厂商候选项，待验证。` : '。本次仅发现通用项。');
      } catch {
        if (token === epoch) id('progress').textContent = '采集失败或数据不完整，未替换已有样本。';
      } finally { if (token === epoch) { sampling = false; update(); } }
    });
    id('preview').addEventListener('click', async () => {
      update(); if (id('preview').disabled) return;
      await readInfo(); update(); if (id('preview').disabled) return;
      id('json').textContent = JSON.stringify(report(getStatus(),info,samples),null,2);
      id('json').hidden = false;
    });
    id('export').addEventListener('click', async () => {
      update(); if (id('export').disabled) return;
      if (getStatus().oplus?.matched && !Object.keys(samples).length && !window.confirm('尚未采集场景，报告不包含电源读数。仍要保存基础报告？')) return;
      saving = true; update();
      try {
        await readInfo();
        const s = getStatus(); if (!live(s)) throw Error('stale');
        const path = '/sdcard/Download/charge_pilot_compat_'+Date.now()+'.json';
        const r = await save(path,JSON.stringify(report(s,info,samples)));
        if (r.errno !== 0) throw Error('save');
        id('saved').textContent = '已保存至 '+path+'，未上传。';
      } catch { id('saved').textContent = '导出失败，请检查实时状态和下载目录写入权限。'; }
      finally { saving = false; update(); }
    });
    update();
    return {update};
  }
  window.ChargePilotCompat = {mount};
})();
