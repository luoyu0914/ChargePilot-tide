#!/usr/bin/env node
// Exercise the editor against real temporary files and a local shell instead of a rooted device.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import vm from 'node:vm';
import {spawnSync} from 'node:child_process';
const read = name => fs.readFileSync(new URL('../module/webroot/' + name, import.meta.url), 'utf8');
const html = read('index.html');
assert.match(html, /<script src="app-profiles.js"><\/script>\s*<script src="app.js">/);
const ids = new Map();
class Element {
  constructor(tag) {this.tag = tag; this.value = ''; this.children = []; this.textContent = ''; this.checked = false;}
  set id(value) {ids.set(value, this);}
  setAttribute(key, value) {this[key] = value;}
  append(...nodes) {this.children.push(...nodes);}
  appendChild(node) {this.append(node); return node;}
  replaceChildren(...nodes) {this.children = nodes;}
  addEventListener(ev, fn) {this['on' + ev] = fn;}
  focus() {this.focused = true;}
  get text() {return this.hidden ? '' : this.textContent + this.children.map(x => x.text).join(' ');}
}
for (const m of html.matchAll(/<(\w+)[^>]*\bid="(ap-[^"]+)"/g)) new Element(m[1]).id = m[2];
const ui = key => ids.get('ap-' + key);
const sandbox = {TextEncoder, window: {confirm: () => true}, document: {getElementById: key => ids.get(key), createElement: tag => new Element(tag)}};
vm.runInNewContext(read('app-profiles.js'), sandbox);
const api = sandbox.window.ChargePilotProfiles;
const encode = s => Buffer.from(s).toString('base64');
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'cp-app-ui-'));
const rules = path.join(dir, 'app-rules.conf');
let pmFails = false, failOn = '', pmCalls = 0, toolAvailable = true, confirms = [];
sandbox.window.confirm = () => confirms.shift() ?? true;
const digest = 'e'.repeat(64);
const apps = ['com.Game','com.reader','com.unknown','com.tencent.tmgp.dfm','com.autonavi.minimap',
  ...Array.from({length:431}, (_,i) => 'com.test.p' + i)];
const names = ['com.Game\t示例游戏','com.tencent.tmgp.dfm\t三角洲行动', 'com.wrong\tDo not trust unrelated rows',
  ...apps.slice(5).map((pkg,i) => pkg + '\t示例' + i),
  'com.autonavi.minimap\t高德地图', 'com.autonavi.minimap\tＡＭＡＰ 导航', '#counts\t432\t2'];
let truncatePage = false, pages = 0;
function exec(cmd) {
  if (cmd.endsWith("/app-catalog.sh' packages")) {pmCalls++; return {errno: pmFails ? 1 : 0, stdout: apps.map(pkg=>'package:'+pkg+'\n').join('')+'.\n'};}
  if (/\/app-catalog\.sh' index(?: refresh)?$/.test(cmd)) return {errno: toolAvailable ? 0 : 11, stdout: `#index\t${digest}\t${names.length}\n.\n`};
  if (cmd.includes("/app-catalog.sh' page ")) {
    const start = Number(cmd.split(' ').at(-1));
    assert.ok(cmd.endsWith(`page ${digest} ${start}`)); pages++;
    return {errno:0, stdout:names.slice(start,start+64).join('\n') + (truncatePage && start === 64 ? '\n' : '\n.\n')};
  }
  if (failOn && cmd.includes(failOn)) return {errno: 1, stderr: '模拟错误'};
  assert.ok(cmd.length < 65000, 'chunk oversized');
  // Model a bridge which appends its own completion marker after each command.
  // A top-level `exit` skips that marker even when its status is zero.
  const r = spawnSync('sh', ['-c', cmd + '\nrc=$?; printf "\\nCP_DONE:%s\\n" "$rc"'], {encoding: 'utf8'});
  const marker = /\nCP_DONE:(\d+)\n$/.exec(r.stdout);
  return marker ? {errno: Number(marker[1]), stdout: r.stdout.slice(0, marker.index), stderr: r.stderr}
                : {errno: 1, stdout: '', stderr: 'shell completion marker missing'};
}
const text = () => fs.readFileSync(rules, 'utf8');
const click = id => ui(id).onclick();
const input = (id, v) => {ui(id).value = v; ui(id).oninput();};
const setCategory = v => {ui('value-CATEGORY').value = v; ui('value-CATEGORY').onchange();};
const manual = (scope, name) => {ui('add-' + scope).value = name; return click('add-' + scope + '-open');};
try {
  const conflict = api.sources("com.conflict image active\ncom.conflict game removed\ncom.history game removed\n", "com.conflict\ncom.legacy\n");
  assert.equal(api.candidate("com.conflict", conflict, ["game","image"]), "image");
  assert.equal(api.candidate("com.history", conflict, ["game","image"]), "game");
  assert.equal(api.candidate("com.legacy", conflict, ["image","game"]), "game");
  const original = '# 用户注释\ncategory game MODE cc\ncategory image KEEP_MIN 90\ncategory image CC_MA 600\ncategory game FUTURE value\n';
  fs.writeFileSync(rules, original);
  fs.mkdirSync(path.join(dir, 'runtime'));
  fs.writeFileSync(path.join(dir, 'runtime/cloud-apps.tsv'), 'com.Game image active\ncom.Game\tgame\tactive\ncom.Game read removed\ncom.reader read active\ncom.uninstalled navigation removed\n');
  fs.writeFileSync(path.join(dir, 'games.list'), 'com.Game\n');
  fs.writeFileSync(path.join(dir, 'config.conf'), 'CHARGE_MODE=thermal\nCC_MA=6000\nWALL_IDLE=430\nWALL_SCREEN_ON=400\nHARD_CUTOFF_TEMP=470\nMIN_SAFE_MA=1000\n');
  const statuses = [], reports = [];
  let global = false;
  const editor = api.mount({moddir: dir, onStats: s => reports.push(s), exec, encode, onStatus: s => statuses.push(s), onGlobal: () => {global = true;},
    parseConfig: s => Object.fromEntries(s.trim().split('\n').map(l => l.split('=')))});
  const load = click('refresh');
  assert.equal(editor.load(), load); // double entry reuses the in-progress load
  assert.equal(editor.ensureLoaded(), load);
  const deepLink = editor.openApp('com.Game');
  const nextConfig = {CHARGE_MODE: 'thermal', CC_MA: '6100', WALL_IDLE: '430', WALL_SCREEN_ON: '400', HARD_CUTOFF_TEMP: '470', MIN_SAFE_MA: '1000'};
  editor.updateConfig(nextConfig); // a save completes while the initial disk read is pending
  assert.equal(await deepLink, true);
  assert.match(ui('from-CC_MA').text, /默认：6100/);
  assert.equal(await editor.ensureLoaded(), true);
  assert.match(ui('title').text, /应用规则/);
  click('back');
  await editor.waitForLabels();
  assert.deepEqual({...reports.at(-1)}, {state:'ready', installed:436, labels:434, categories:3, active:2, history:1, matched:2, rules:0, systemLabels:432, apkLabels:2});
  assert.equal(pmCalls, 1); assert.equal(ui('controls').disabled, false);
  assert.ok(statuses.includes('名单已读取'));
  assert.equal(ui('list').text, '');
  click('global'); assert.equal(global, true);
  assert.equal(pages, 7);
  for (const word of ['地图', '高德', '高 德 地 图', 'amap', '导航', 'autonavi']) {
    input('search',word);
    assert.match(ui('list').text, /高德地图.*com\.autonavi\.minimap/);
  }
  for (const word of ['minimap高德', '地图amap', '地图\u0000amap']) {
    input('search', word);
    assert.doesNotMatch(ui('list').text, /com\.autonavi\.minimap/);
  }
  input('search', '三角洲');
  assert.match(ui('list').text, /三角洲行动.*com\.tencent\.tmgp\.dfm/);
  input('search', 'com.unknown');
  assert.match(ui('list').text, /com\.unknown/); // installed but absent from all rule files
  assert.equal(text(), original);
  // A populated search index must not outlive either source of names.
  apps.splice(apps.indexOf('com.unknown'), 1, 'com.replacement');
  const firstName = names[0];
  names[0] = 'com.Game\t改名应用';
  await click('refresh'); await editor.waitForLabels();
  assert.doesNotMatch(ui('list').text, /com\.unknown/);
  input('search', 'replacement'); assert.match(ui('list').text, /com\.replacement/);
  input('search', '改名'); assert.match(ui('list').text, /改名应用.*com\.Game/);
  input('search', '示例游戏'); assert.doesNotMatch(ui('list').text, /com\.Game/);
  apps.splice(apps.indexOf('com.replacement'), 1, 'com.unknown');
  names[0] = firstName;
  await click('refresh'); await editor.waitForLabels();
  input('search', '示例游戏');
  assert.match(ui('list').text, /示例游戏.*com.Game.*游戏.*云端已移除/);
  assert.doesNotMatch(ui('list').text, /com.reader|com.wrong/);
  const game = ui('list').children.find(row => row.className === 'ap-row');
  game.children[1].onclick();
  assert.match(ui('title').text, /示例游戏/);
  assert.equal(ui('value-MODE').value, 'cc');
  assert.match(ui('from-MODE').text, /分类模板：恒流/);
  assert.match(ui('from-ALLOW_PSEUDO').text, /默认：开启/);
  input('value-NIGHT_EXCEPTION', '1'); input('value-CC_MA', '4000');
  confirms = [false, false];
  assert.equal(await editor.leave(), false);
  confirms = [false, false];
  assert.equal(await click('back'), false);
  assert.match(ui('title').text, /应用规则/);
  assert.equal(text(), original);
  editor.updateConfig({...nextConfig, CC_MA: '6000', MIN_SAFE_MA: '4500', HARD_CUTOFF_TEMP: '460'});
  assert.match(ui('controls').text, /电池硬红线：46 °C/);
  assert.equal(ui('value-CC_MA').value, '4000');
  confirms = [true];
  assert.equal(await editor.leave(), false); // global config now invalidates the draft
  assert.match(ui('status').text, /无法保存/);
  assert.equal(text(), original);
  editor.updateConfig({...nextConfig, CC_MA: '6000'});
  confirms = [true];
  assert.equal(await editor.leave(), true);
  assert.match(text(), /app com.Game NIGHT_EXCEPTION 1/);
  assert.match(text(), /app com.Game CC_MA 4000/);
  assert.ok(text().startsWith(original));
  assert.match(ui('from-CC_MA').text, /应用覆盖：4000/);
  click('back'); input('search', ''); click('apps');
  assert.doesNotMatch(ui('list').text, /com.uninstalled/);
  ui('all').checked = true; ui('all').onchange();
  assert.match(ui('list').text, /com.uninstalled.*未安装.*云端已移除/);
  click('back'); click('groups');
  input('order', 'image game navigation read');
  confirms = [true];
  assert.equal(await editor.openApp('com.Game'), true);
  assert.match(text(), /order image game navigation read/);
  assert.match(ui('origin').text, /自动匹配：图像/);
  assert.match(ui('from-KEEP_MIN').text, /分类模板：90/);
  click('inherit-CC_MA'); assert.match(ui('from-CC_MA').text, /默认：6000.*低于安全下限/);
  setCategory('global');
  assert.match(ui('origin').text, /继承：仅跟随全局；自动匹配：图像/);
  assert.match(ui('from-KEEP_MIN').text, /默认：15/);
  assert.match(ui('from-NIGHT_EXCEPTION').text, /应用覆盖：开启/);
  await click('save');
  assert.match(text(), /app com.Game CATEGORY global/);
  click('reset'); await click('save');
  assert.match(text(), /app com.Game CATEGORY global/);
  assert.doesNotMatch(text(), /app com.Game (CC_MA|NIGHT_EXCEPTION|DELETED)/);
  click('back'); click('groups'); manual('category', 'navigation');
  assert.doesNotMatch(ui('fields').text, /夜间限流例外/);
  input('value-KEEP_MIN', '241'); await click('save'); assert.doesNotMatch(text(), /category navigation/);
  input('value-KEEP_MIN', '20');
  confirms = [true];
  assert.equal(await click('back'), true);
  assert.match(text(), /category navigation KEEP_MIN 20/);
  click('group-navigation'); input('value-KEEP_MIN', '30');
  confirms = [false, false];
  assert.equal(await editor.openApp('com.Game'), false);
  assert.equal(ui('value-KEEP_MIN').value, '30');
  confirms = [false, true];
  assert.equal(await click('back'), true);
  assert.doesNotMatch(text(), /category navigation KEEP_MIN 30/);
  click('back'); click('apps');
  manual('app', 'bad;input'); assert.match(ui('status').text, /有效的应用包名/);
  manual('app', 'com.abandoned');
  confirms = [false, true];
  assert.equal(await editor.leave(), true);
  assert.equal(ui('title').text, '应用规则');
  assert.doesNotMatch(text(), /com.abandoned/);
  manual('app', 'com.manual'); setCategory('navigation'); input('value-BYPASS', 'prefer'); await click('save');
  assert.match(text(), /app com.manual CATEGORY navigation/);
  assert.match(text(), /app com.manual DELETED 0/);
  assert.match(ui('from-KEEP_MIN').text, /分类模板：20/);
  click('inherit-BYPASS'); await click('save'); assert.doesNotMatch(text(), /app com.manual BYPASS/);
  click('delete'); assert.doesNotMatch(text(), /app com.manual DELETED 1/);
  await click('save'); assert.match(text(), /app com.manual DELETED 1/);
  assert.equal(ui('value-CATEGORY').disabled, true);
  assert.match(ui('origin').text, /不参与匹配/);
  click('back'); assert.match(ui('list').text, /com.manual.*手动已删除/);
  await editor.openApp('com.manual'); click('delete'); await click('save'); assert.match(text(), /app com.manual DELETED 0/);
  setCategory('read;bad'); await click('save'); assert.doesNotMatch(text(), /read;bad/);
  setCategory('read'); const before = text();
  failOn = '| base64 -d';
  confirms = [true];
  assert.equal(await editor.openApp('com.Game'), false);
  failOn = '';
  assert.equal(text(), before); assert.match(ui('status').text, /保存失败/); assert.equal(ui('value-CATEGORY').value, 'read');
  assert.ok(!fs.readdirSync(dir).some(f => f.includes('.stage.')));
  fs.appendFileSync(rules, '# other editor\n'); await click('save');
  assert.equal(text(), before + '# other editor\n'); assert.match(ui('status').text, /重新读取/);
  fs.writeFileSync(path.join(dir, 'runtime/fresh-app-defaults'), ''); toolAvailable = false;
  confirms = [false, true];
  await click('refresh'); click('apps'); assert.match(ui('list').text, /无法获取名称.*com.Game/);
  input('search', 'com.tencent.tmgp.dfm'); assert.match(ui('list').text, /com\.tencent\.tmgp\.dfm/);
  assert.equal(reports.at(-1).state, 'labels_error');
  assert.equal(reports.at(-1).labels, null);
  assert.equal(reports.at(-1).labelError, 'reader');
  truncatePage = true; toolAvailable = true;
  await click('refresh'); await editor.waitForLabels();
  assert.equal(reports.at(-1).labelError, 'bridge');
  assert.equal(reports.at(-1).labels, null);
  truncatePage = false;
  pmFails = true;
  await click('refresh'); assert.match(ui('status').text, /读取已安装应用失败/);
  assert.equal(reports.at(-1).state, 'packages_error');
  assert.equal(reports.at(-1).installed, null);
  await editor.openApp('com.Game'); assert.match(ui('from-ALLOW_PSEUDO').text, /默认：关闭/);
  const reload = click('refresh');
  assert.equal(editor.ensureLoaded(), reload);
  assert.equal(await editor.openApp('com.reader'), true);
  assert.match(ui('title').text, /com.reader.*应用规则/);
  failOn = "cat '" + rules; await click('refresh'); assert.equal(ui('controls').disabled, true); failOn = '';
  fs.unlinkSync(rules); await click('refresh'); assert.equal(ui('controls').disabled, false); assert.ok(!fs.existsSync(rules));
  const large = '#$(echo not-shell-code)\n'.repeat(5000);
  await api.saveRules(exec, encode, rules, '', large); assert.equal(text(), large);
  await api.saveRules(exec, encode, rules, large, ''); assert.equal(text(), '');
  assert.throws(() => api.patch('', 'category', 'game', {NIGHT_EXCEPTION: '1'}));
  assert.throws(() => api.patch('', 'app', 'com.example', {DELETED: '2'}));
  assert.throws(() => api.patch('', 'order', '', ['read', 'read']));
  assert.throws(() => api.parseRules('order ' + Array.from({length: 33}, (_, i) => 'c' + i).join(' ')));
  console.log('PASS: profile editor loading, config updates, draft navigation, inheritance, priorities, tombstones and atomic saves');
} finally {fs.rmSync(dir, {recursive: true, force: true});}
