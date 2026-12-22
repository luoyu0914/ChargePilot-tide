(function () {
  'use strict';
  const fields = [
    ['电池温度', '°C', 'temp', 1, 1], ['功率', 'W', 'power', 9, 1000],
    ['电流', 'A', 'curr', 4, 1000], ['电压', 'V', 'pred', 10, 1000], ['电量', '%', 'wall', 6, 1],
    ['处理器温度', '°C', 'cpu', 21, 1]
  ];
  const BLOCK = 7200, CHUNK = 256;
  const stamp = t => new Date(t * 1000).toLocaleString('zh-CN', {hour12:false});
  const time = t => new Date(t * 1000).toTimeString().slice(0,8);
  const duration = t => `${Math.floor(t/60)}分${t%60}秒`;
  const num = v => v && Number.isFinite(+v) ? +v : null;
  const signed = n => (n > 0 ? '+' : '') + n;
  const clamp = (v, a, b) => Math.min(b, Math.max(a, v));
  const fmt = (v,i) => v == null ? '—' : v.toFixed([1,2,3,3,0,1][i]) + fields[i][1];
  function parse(line) {
    const c = line.split(',');
    if (c.length < 10 || !/^\d+$/.test(c[0])) throw Error('采样格式异常');
    return { t:+c[0], wall:num(c[3]), step:num(c[12]), mode:c[13], hard:c[7]==='hard_cutoff',
      src:c[8], scene:c[15], shadow:c[16], suggestion:c[16]==='ready' && num(c[17])>0?num(c[17])/1000:null,
      target:num(c[5])>0?num(c[5])/1000:null, forecast:num(c[2]),
      net:num(c[18]), lead:num(c[19]), external:c[20]==='1',
      values:fields.map(([, , , col, scale]) => {
        const n = num(c[col]);
        return n == null || (col === 21 && (n < 5 || n > 130)) ? null : n/scale;
      }) };
  }
  function eventAt(p, prev) {
    const tags = [];
    if (p.hard && !prev?.hard) tags.push('硬红线保护');
    if (!p.hard && prev?.hard) tags.push('退出硬保护');
    if (p.mode !== prev?.mode) {
      if (p.mode === 'yielded') tags.push('让出控制');
      if (p.mode === 'pending') tags.push('恢复待确认');
      if (p.mode === 'observe') tags.push('仅观察');
      if (prev && p.mode === 'active') tags.push('策略可用');
    }
    if (p.step) tags.push(`${p.step < 0 ? '温控收紧' : '温控回升'} ${signed(p.step)} mA${p.mode === 'observe' ? '（模拟）' : ''}`);
    return tags.join(' · ');
  }
  window.mountHistory = function ({moddir, exec, navigate, cleared}) {
    const el = id => document.getElementById('hist-'+id);
    const on = (id, fn) => el(id).addEventListener('click', fn);
    const note = msg => { el('status').textContent = msg; };
    const bin = `'${moddir}/bin/charged'`;
    const prefix = `${bin} --help 2>&1 | grep -q -- '--history QUERY' && ${bin} --moddir '${moddir}' --history`;
    let serial = 0, items = [], cursor = 0, pageEnd = 0, pages = [], session;
    let rows = [], offset = 0, left = 0, span = 0, point = 0, drag;
    const visible = new Set([0,1]);
    async function query(q) {
      const res = await exec(`${prefix} '${q}'`, 60000);
      if (res.errno) throw Error('历史读取失败，请检查归档与模块版本后刷新');
      return res.stdout.trim().split(/\r?\n/);
    }
    let profileRequest = 0;
    const profileStatus = msg => { el('learn-status').textContent = msg; };
    const scenes = {idle:'息屏',screen:'亮屏',game:'游戏'};
    const references = new Map();
    function showReference(p) {
      const line = el('reference');
      line.hidden = true;
      line.textContent = '';
      if (!compare || !p || p.suggestion == null || p.external || p.values[0] == null || !(p.values[2] > 0)) return;
      const band = Math.floor(p.values[0]/2)*2;
      const ref = references.get(`${p.src}:${p.scene}:${band}`);
      if (!ref) return;
      const diff = Math.round(p.values[2]*1000) - ref.avg;
      line.textContent = `同组历史 · ${ref.stable} 个稳定窗均值 ${ref.avg} mA · 此点实测差 ${signed(diff)} mA。仅供对照，不是限流建议。`;
      line.hidden = false;
    }
    function forgetProfile() {
      ++profileRequest;
      references.clear();
      showReference(null);
      el('learn-data').replaceChildren();
      profileStatus('仅统计启用潮汐温控后的有效样本。');
    }
    on('learn', async () => {
      forgetProfile();
      const request = profileRequest;
      profileStatus('正在汇总本机历史…');
      try {
        const lines = await query('profile');
        if (request !== profileRequest) return;
        let total = 0;
        for (const row of lines.slice(1)) {
          const [src,scene,...values] = row.split(',');
          const [temp,n,windows,stable,lo,hi,avg] = values.map(Number);
          if (!['wired','wireless'].includes(src) || !Object.keys(scenes).includes(scene) || values.length!==7 ||
              !values.slice(0,stable ? 7 : 4).every(x=>/^\d+$/.test(x) && Number.isSafeInteger(+x)) ||
              temp%2 || temp>54 || stable>windows || windows*61>n ||
              (stable && !(lo>0 && lo<=avg && avg<=hi && hi<=25000))) continue;
          total += n;
          const box = document.createElement('p');
          const amount = stable>=10?'较多':stable>=3?'有限':'不足';
          const matched = stable>=10 && stable>=windows*0.8 && hi-lo<=500;
          if (matched) references.set(`${src}:${scene}:${temp}`, {stable,avg});
          box.textContent = `${src==='wired'?'有线':'无线'} · ${scenes[scene]} · ${temp}–${temp+2}°C · ${n} 点\n`+
            `稳定 ${stable}/${windows} 窗 · 证据${amount}`+
            (stable ? ` · ${lo}–${hi} mA（均值 ${avg}）` : '')+
            (matched ? ' · 可逐点对照' : ' · 仅汇总');
          el('learn-data').append(box);
        }
        showReference(rows[point]);
        profileStatus(total ? `共 ${total} 个有效点。区间是历史观测，不是安全上限。` : '暂无有效样本。请先启用潮汐温控并保持连续接电。');
      } catch (e) { if (request === profileRequest) profileStatus(e.message); }
    });
    on('learn-export', async () => {
      const path = `/sdcard/Download/charge_pilot_thermal_${Date.now()}.csv`;
      const request = ++profileRequest;
      profileStatus('正在导出…');
      const res = await exec(`if ${prefix} 'profile' > '${path}.partial' && mv -f '${path}.partial' '${path}'; then echo saved; else rm -f '${path}.partial'; exit 1; fi`, 60000);
      if (request === profileRequest) profileStatus(!res.errno && res.stdout.trim()==='saved' ? `已导出至 ${path}` : '导出未确认，请检查下载目录');
    });
    on('learn-clear',()=>el('learn-confirm').showModal());
    on('learn-cancel',()=>el('learn-confirm').close());
    on('learn-reset', async () => {
      el('learn-confirm').close();
      forgetProfile();
      const request = profileRequest;
      try {
        await query('profile-reset-confirmed');
        if (request === profileRequest) profileStatus('档案已重置，后续仅统计新样本。');
      } catch { if (request === profileRequest) profileStatus('重置未确认，请等待导出结束后重新汇总。'); }
    });
    let compare = false;
    on('compare', () => {
      compare = !compare;
      el('compare').textContent = compare ? '退出对照' : '温控对照';
      el('key').hidden = !compare;
      if (compare) {
        visible.clear(); visible.add(0); visible.add(2);
        if (rows.some(p=>p.values[5]!=null)) visible.add(5);
        Array.from(el('metrics').children).forEach((b,i)=>b.setAttribute('aria-pressed',visible.has(i)));
      }
      draw();
    });
    async function load(end = 0) {
      const id = ++serial;
      el('detail').hidden = el('summary').hidden = true;
      el('old').disabled = el('new').disabled = el('select').disabled = true;
      el('select').replaceChildren();
      note('正在整理接电记录…');
      try {
        const lines = await query(`list:${end}`);
        if (id !== serial) return;
        const [bytes,total] = lines.shift().split(',').map(Number);
        if (!Number.isSafeInteger(total) || !Number.isSafeInteger(bytes)) throw Error('历史摘要无效');
        pageEnd = end ? Math.min(total,end) : total;
        cursor = pageEnd - lines.length;
        items = lines.map(line => {
          const [key,a,b,w,from,to,peak,avg,count] = line.split(',');
          if (!/^\d+:\d+:\d+$/.test(key) || !/^\d+$/.test(count) || !Number.isSafeInteger(+count) || +count < 1)
            throw Error('记录索引无效');
          return {key,start:+a,end:+b,wireless:+w,from:+from,to:+to,peak:+peak,avg:num(avg),count:+count};
        });
        el('count').textContent = `共 ${total} 次`;
        el('size').textContent = bytes < 1048576 ? `${(bytes/1024).toFixed(1)} KiB` : `${(bytes/1048576).toFixed(2)} MiB`;
        el('old').disabled = cursor <= 0;
        el('new').disabled = !pages.length;
        if (!items.length) return note('还没有接电记录。接电后点刷新查看。');
        items.forEach((s,i) => el('select').add(new Option(`${stamp(s.start)} · ${s.wireless?'无线':'有线'}`, i)));
        el('select').disabled = false;
        select(0);
      } catch (err) { if (id === serial) note(err.message); }
    }
    function select(index) {
      session = items[index];
      const s = session;
      const summary = el('summary');
      summary.replaceChildren();
      for (const [name,value] of [['接电时长',duration(s.end-s.start)],['电量变化',`${signed(s.to-s.from)}%`],
          ['电池最高温度',fmt(s.peak,0)],['平均净功率',fmt(s.avg == null ? null : s.avg/1000,1)]]) {
        const box = document.createElement('div'), val = document.createElement('b');
        val.textContent = value; box.append(name,val); summary.append(box);
      }
      summary.hidden = false;
      readBlock(Math.floor((s.count-1)/BLOCK)*BLOCK);
    }
    async function readBlock(start) {
      const id = ++serial, s = session, end = Math.min(start+BLOCK, s.count);
      el('detail').hidden = true;
      const data = [];
      try {
        // Include one context row across page boundaries to avoid spurious transitions.
        for (let pos = start ? start-1 : 0; pos < end; pos += CHUNK) {
          note(`正在读取采样 ${data.length} / ${end-start}`);
          const n = Math.min(CHUNK, end-pos);
          const lines = await query(`rows:${s.key}:${pos}:${n}`);
          if (id !== serial) return;
          if (lines.length !== n) throw Error('采样不完整，请刷新');
          for (const line of lines) {
            const p = parse(line);
            p.tag = eventAt(p, data[data.length-1]);
            data.push(p);
          }
        }
        if (start) data.shift();
        rows = data; offset = start; left = 0; span = rows.length; point = span-1;
        el('slider').max = point;
        el('block').hidden = s.count <= BLOCK;
        el('prev').disabled = !start; el('next').disabled = end === s.count;
        el('range').textContent = `${start+1}–${end} 点`;
        note(`${time(s.start)} – ${time(s.end)} · ${s.from}% → ${s.to}% · ${s.count} 点`);
        el('detail').hidden = false;
        draw();
      } catch (err) { if (id === serial) note(err.message); }
    }
    function draw() {
      const subset = rows.slice(left,left+span), first = subset[0].t, last = subset[span-1].t;
      const x = p => 48 + 300*(p.t-first)/Math.max(1,last-first);
      const plots = [];
      fields.forEach(([name,unit,color],i) => {
        if (!visible.has(i)) return;
        const values = subset.map(p=>p.values[i]).filter(v=>v!=null);
        const overlays = !compare ? [] : i===0 ? [['forecast','pred','4 3']] : i===2 ?
          [['target','wall','6 3'],['suggestion','power','none']] : [];
        for (const [key] of overlays) for (const p of subset) if (p[key]!=null) values.push(p[key]);
        if (!values.length) { plots.push(`<p class="q-sub">${name} · 此段无数据</p>`); return; }
        if (!i) values.push(...subset.map(p=>p.wall).filter(v=>v>0));
        const lo = Math.min(...values), hi = Math.max(...values);
        const pad = Math.max([.2,.1,.01,.01,1,1][i],(hi-lo)*.08);
        const y = v => 117-104*(v-lo+pad)/(hi-lo+2*pad);
        function line(get) {
          let path = '', prev = null;
          for (const p of subset) {
            const v = get(p);
            if (v == null) { prev = null; continue; }
            const connect = prev && p.t>prev.t && p.t-prev.t <= (i===5?1:5);
            path += `${connect?'L':'M'}${x(p).toFixed(1)},${y(v).toFixed(1)}`;
            if (!connect && i===5) path += 'h0';
            prev = p;
          }
          return path;
        }
        let svg = '';
        for (const v of new Set([hi,(hi+lo)/2,lo])) {
          svg += `<text x="43" text-anchor="end" y="${y(v)+4}">${+v.toFixed(i===3?3:1)}</text><path stroke="var(--border)" d="M48 ${y(v)}H348"/>`;
        }
        if (!i) svg += `<path fill="none" stroke="var(--wall)" stroke-dasharray="5 4" d="${line(p=>p.wall>0?p.wall:null)}"/>`;
        svg += `<path fill="none" stroke="var(--${color})" stroke-linecap="round" stroke-width="2.2" d="${line(p=>p.values[i])}"/>`;
        for (const [key,tint,dash] of overlays)
          svg += `<path fill="none" stroke="var(--${tint})" stroke-width="1.7" stroke-dasharray="${dash}" d="${line(p=>p[key])}"/>`;
        for (const p of subset) if (i!==5 && p.tag && p.values[i]!=null)
          svg += `<circle cx="${x(p)}" cy="${y(p.values[i])}" r="3.5" fill="var(--${p.hard?'danger':'wall'})"/>`;
        const picked = rows[point];
        svg += `<path stroke="var(--muted)" d="M${x(picked)} 8V119"/>`;
        if (picked.values[i]!=null) svg += `<circle cx="${x(picked)}" cy="${y(picked.values[i])}" r="4" fill="var(--${color})"/>`;
        plots.push(`<strong>${name} · ${unit}</strong><svg viewBox="0 0 360 147" role="img" aria-label="${name}曲线">${svg}<text x="48" y="140">${time(first)}</text><text x="348" text-anchor="end" y="140">${time(last)}</text></svg>`);
      });
      el('charts').innerHTML = plots.join('');
      el('slider').value = point;
      el('more').disabled = span <= 10;
      el('less').disabled = span === rows.length;
      const p = rows[point];
      showReference(p);
      el('point').textContent = [time(p.t),...fields.map(([name],i)=>name+' '+fmt(p.values[i],i)),p.tag].filter(Boolean).join(' · ');
      if (compare) {
        const state = {warming:'预热中',paused:'已暂停',ready:'建议可用',off:'未启用'}[p.shadow] || '旧记录';
        el('point').textContent += ` · 预测 ${fmt(p.forecast,0)} · 原目标 ${fmt(p.target,2)} · 潮汐建议 ${fmt(p.suggestion,2)}（${state}）`+
          (scenes[p.scene] ? ` · ${scenes[p.scene]}` : '')+
          (p.net!=null ? ` · 净散热估计 ${p.net} W · 惯性余量 ${p.lead}°C` : '')+
          (p.external ? ' · 疑似外部加热' : '');
      }
      const events = el('events');
      events.replaceChildren();
      subset.forEach((p,i) => {
        if (!p.tag) return;
        const button = document.createElement('button');
        button.textContent = `${time(p.t)}  ${p.tag}`;
        button.onclick = () => { point = left+i; draw(); };
        events.append(button);
      });
      if (!events.childElementCount) events.textContent = '此段没有记录到温控变化';
    }
    function zoom(n) {
      span = clamp(n, Math.min(10,rows.length),rows.length);
      left = clamp(point-Math.floor(span/2),0,rows.length-span);
      draw();
    }
    fields.forEach(([name,,color],i) => {
      const b = document.createElement('button'); b.textContent = name;
      b.style.setProperty('--series',`var(--${color})`);
      b.setAttribute('aria-pressed',visible.has(i));
      b.onclick = () => {
        if (visible.has(i) && visible.size === 1) return;
        if (visible.has(i)) visible.delete(i); else visible.add(i);
        b.setAttribute('aria-pressed',visible.has(i)); draw();
      };
      el('metrics').append(b);
    });
    const charts = el('charts');
    charts.onpointerdown = e => {
      if (!e.isPrimary) return;
      charts.setPointerCapture(e.pointerId);
      drag = {x:e.clientX,left,point};
    };
    charts.onpointermove = e => {
      if (!drag || !e.isPrimary || Math.abs(e.clientX-drag.x)<4) return;
      drag.moved = true;
      left = clamp(drag.left + Math.round((drag.x-e.clientX)*span/charts.clientWidth),0,rows.length-span);
      point = clamp(drag.point+left-drag.left,left,left+span-1);
      draw();
    };
    charts.onpointercancel = () => { drag = null; };
    charts.onpointerup = e => {
      if (!drag || !e.isPrimary) return;
      if (!drag.moved) {
        const f = clamp(((e.clientX-charts.getBoundingClientRect().left)/charts.clientWidth*360-48)/300,0,1);
        const t = rows[left].t+f*(rows[left+span-1].t-rows[left].t);
        point = left;
        for (let i=left+1;i<left+span;i++) if (Math.abs(rows[i].t-t)<Math.abs(rows[point].t-t)) point=i;
        draw();
      }
      drag = null;
    };
    el('slider').oninput = () => {
      point = +el('slider').value;
      if (point < left || point >= left+span) zoom(span); else draw();
    };
    on('more',()=>zoom(Math.ceil(span/2))); on('less',()=>zoom(span*2)); on('fit',()=>zoom(rows.length));
    on('prev',()=>readBlock(offset-BLOCK)); on('next',()=>readBlock(offset+BLOCK));
    el('select').onchange = () => select(+el('select').value);
    on('old',()=>{ pages.push(pageEnd); load(cursor); });
    on('new',()=>load(pages.pop()));
    const open = () => { forgetProfile(); pages = []; load(); };
    on('open',()=>navigate('tab-history')); on('back',()=>navigate('tab-home')); on('refresh',open);
    on('export',async () => {
      const s = session, id = serial;
      const path = `/sdcard/Download/charge_pilot_${s.start}_${Date.now()}.csv.zst`;
      el('export').disabled = true;
      const res = await exec(`if ${prefix} 'export:${s.key}:0:${s.count}' > '${path}.partial' && mv -f '${path}.partial' '${path}'; then echo saved; else rm -f '${path}.partial'; exit 1; fi`);
      el('export').disabled = false;
      if (id === serial) note(!res.errno && res.stdout.trim()==='saved' ? `已导出 ${s.count} 点至 ${path}` : '导出失败，请刷新记录并检查存储空间');
    });
    on('clear',()=>el('confirm').showModal()); on('cancel',()=>el('confirm').close());
    on('delete',async () => {
      el('confirm').close(); ++serial;
      el('clear').disabled = true;
      try {
        await query('clear-confirmed');
        cleared(); open();
      } catch { note('清理未完成，请等待导出结束后刷新重试'); }
      finally { el('clear').disabled = false; }
    });
    return {open, leave(){ forgetProfile(); ++serial; drag = null; }};
  };
})();
