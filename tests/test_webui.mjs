#!/usr/bin/env node
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const webroot = process.env.CP_PACKAGED_WEBROOT || path.resolve(__dirname, "../module/webroot");

const html = fs.readFileSync(path.join(webroot, "index.html"), "utf8");
const css = fs.readFileSync(path.join(webroot, "style.css"), "utf8");
const js = fs.readFileSync(path.join(webroot, "app.js"), "utf8");

const compat = fs.readFileSync(path.join(webroot, 'compat.js'), 'utf8');
assert.match(html, /<script src="compat.js"><\/script>\s*<script src="app-profiles.js">/);
// 1. Zero external CDN check
const externalUrlRe = /https?:\/\//i;
assert.equal(externalUrlRe.test(html), false, "index.html must not contain external URLs");
assert.equal(externalUrlRe.test(css), false, "style.css must not contain external URLs");
assert.equal(externalUrlRe.test(compat), false, 'no external WebView navigations or assets');
assert.equal(externalUrlRe.test(js), false, "app.js must not contain external URLs");

// The policy subpage is internal. Every static id, setting group and accessible control is unique.
const allIds = [...html.matchAll(/\sid="([^"]+)"/g)].map(m => m[1]);
const historyJs = fs.readFileSync(path.join(webroot, "history.js"), "utf8");
new vm.Script(historyJs, { filename: "history.js" });
assert.equal(externalUrlRe.test(historyJs), false);
assert.match(html, /<script src="history\.js"><\/script>[\s\S]*<script src="app\.js">/);
assert.ok(allIds.includes("tab-history"));
for (const [, name] of historyJs.matchAll(/\b(?:el|on)\('([a-z-]+)'/g))
  assert.ok(allIds.includes(`hist-${name}`), `missing history control: ${name}`);
assert.equal(allIds.length, new Set(allIds).size);
assert.equal((html.match(/class="tab-btn/g) || []).length, 3);
for (const m of html.matchAll(/<label for="([^"]+)"/g)) assert.ok(allIds.includes(m[1]), m[1]);
for (const key of ['heat','current','game','bypass','soc','night','limits','feedback','device','cloud','thermal','log'])
  assert.ok(html.includes(`<details class="fold" id="group-${key}">`));
for (const id of [
  "tab-home", "tab-thermal", "tab-scenes", "tab-diag",
  "quick-dry-run", "quick-bypass-manual", "trend-svg",
  "cfg-band", "cfg-cc-bypass-wall", "cfg-bypass-guard", "cfg-bypass-min-soc",
  "cfg-soc-enable", "cfg-night-enable", "diag-cap-tbody", "btn-reprobe",
  "btn-save-override", "diag-log-box", "btn-export-diag"
]) {
  assert.ok(html.includes(`id="${id}"`), `Missing element #${id} in index.html`);
}

// 3. Static JS syntax check via vm.Script
new vm.Script(js, { filename: "app.js" });

// 4. Lightweight DOM + mock ksu.exec functional verification
class MockElement {
  constructor(tag = "div", id = "") {
    this.tagName = tag.toUpperCase();
    this.id = id;
    this.value = "";
    this.checked = false;
    this.textContent = "";
    this.innerHTML = "";
    this.style = { setProperty(key, value) { this[key] = value; } };
    this.attrs = {};
    this.children = [];
    this.listeners = {};
    this._classes = new Set();
    this.classList = {
      add: (c) => this._classes.add(c),
      remove: (c) => this._classes.delete(c),
      toggle: (c, force) => {
        if (force === undefined) {
          if (this._classes.has(c)) this._classes.delete(c);
          else this._classes.add(c);
        } else if (force) this._classes.add(c);
        else this._classes.delete(c);
      },
      contains: (c) => this._classes.has(c)
    };
  }
  set className(v) { this._classes = new Set(String(v).split(/\s+/).filter(Boolean)); }
  get className() { return Array.from(this._classes).join(" "); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  getAttribute(k) { return this.attrs[k] ?? null; }
  addEventListener(ev, fn) { (this.listeners[ev] ||= []).push(fn); }
  dispatch(ev, extra = {}) {
    for (const fn of this.listeners[ev] || []) fn({ target: this, ...extra });
  }
  showModal() { this.open = true; }
  close() { this.open = false; }
  focus() {}
  appendChild(c) { this.children.push(c); return c; }
  append(...nodes) { this.children.push(...nodes); }
  replaceChildren(...nodes) { this.children = nodes; }
  get childElementCount() { return this.children.length; }
  querySelector(sel) {
    if (sel === ".kv-k") return (this._kvK ||= new MockElement("div"));
    if (sel === ".kv-v") return (this._kvV ||= new MockElement("div"));
    return new MockElement("div");
  }
}

const byId = new Map();
const idRegex = /id="([^"]+)"/g;
let m;
while ((m = idRegex.exec(html)) !== null) {
  byId.set(m[1], new MockElement("div", m[1]));
}

const tabBtns = ["tab-home", "tab-thermal", "tab-scenes", "tab-diag"].map((t) => {
  const b = new MockElement("button");
  b.setAttribute("data-tab", t);
  return b;
});
const tabPanels = ["tab-home", "tab-thermal", "tab-scenes", "tab-diag"].map((t) => byId.get(t));
const ccChips = ["2000", "4500", "6000", "8000"].map((v) => {
  const c = new MockElement("button");
  c.setAttribute("data-cc", v);
  return c;
});
byId.get("mode-btn-thermal").setAttribute("data-mode", "thermal");
byId.get("mode-btn-cc").setAttribute("data-mode", "cc");

const mockFs = {
  "/data/adb/modules/charge_pilot/config.conf":
    "DRY_RUN=0\nCHARGE_MODE=thermal\nWALL_IDLE=430\nWALL_SCREEN_ON=400\nBAND=3\nCC_BYPASS_THERMAL_WALL=0\nBYPASS_LOW_SOC_GUARD=1\nBYPASS_MIN_SOC=20\nBYPASS_AUTO_GAME=0\nFUTURE_KEY=keep=me\n",
  "/data/adb/modules/charge_pilot/games.list": "com.miHoYo.Yuanshen\n",
  "/data/adb/modules/charge_pilot/runtime/status.json": JSON.stringify({
    version: "1.0.4",
    ts: Math.floor(Date.now() / 1000),
    pid: 1234,
    running: true,
    effective_dry_run: false,
    auto_dry_run: false,
    state: "thermal",
    manual_charge_action: "stop",
    reason: "thermal_hold_12000mA",
    source: "wired",
    protocol: "PD_PPS",
    screen: "idle",
    temp_c: 35.2, cpu_temp_c: 55.7, cpu_zone: 8, cpu_zones_valid: 3,
    pred_temp_c: 36.1,
    slope_c_min: 1.2,
    active_wall_c: 43.0,
    soc: 65,
    voltage_mv: 4120,
    current_ma: 6500,
    power_mw: 26780,
    target_ma: 12000,
    device: "warsaw",
    model: "M332BF",
    hal: {
      backend: "profile:warsaw",
      profile: "warsaw.conf",
      caps_mask: 27,
      wired_curr: true,
      wireless_curr: true,
      true_bypass: false,
      pseudo_bypass: true,
      charge_disable: true,
      input_suspend: false,
      wired_node: "/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr",
      wired_unit: "uA",
      wireless_node: "/sys/devices/platform/soc/soc:mca_charger_thermal/wireless_chg_curr",
      wireless_unit: "uA",
      micharge_bypass: true,
      micharge_stop: true
    }
  }),
  "/data/adb/modules/charge_pilot/runtime/history.csv":
    "ts,temp_c,pred_c,wall_c,current_ma,target_ma,soc,state,src\n" +
    "1000,33.0,33.5,43.0,7000,12000,60,thermal,wired\n" +
    "1003,33.5,34.2,43.0,6800,12000,61,thermal,wired,27000,4100,hold,0,active,,,off,,,,,54.1\n" +
    "1004,34.1,35.0,43.0,6500,12000,62,thermal,wired,26300,4100,hold,0,active,,,off,,,,,55.7\n",
  "/data/adb/modules/charge_pilot/runtime/daemon.log": "2026-12-02T00:00:00Z [INFO] ChargePilot started\n"
};

const executedCmds = [];
let configReadFailure = false;
let sample = () => ({errno:1,stdout:""});
let lookup = () => ({errno:1,stdout:''});
const mockExec = (cmd) => {
  executedCmds.push(cmd);
  if (cmd.includes("--export-history >")) return {errno:0,stdout:"saved\n"};
  if (cmd.endsWith("/device-catalog.sh' oplus-extra")) return {errno:0,stdout:'battery/cool_down\tro\t0\n.\n'};
  if (cmd.endsWith("/device-catalog.sh' sample")) return sample();
  if (cmd.endsWith("/device-catalog.sh' info")) return {errno:0,stdout:'Redmi\nsun\n17\n6.6.118\n.\n'};
  if (cmd.includes("/device-catalog.sh' lookup ")) return lookup(cmd);
  const catM = cmd.match(/^cat '([^']+)'/);
  if (catM && configReadFailure && catM[1].endsWith("/config.conf")) return {errno: 1, stdout: "DRY_RUN=0\n", stderr: "read failed"};
  if (catM) return { errno: 0, stdout: mockFs[catM[1]] || "", stderr: "" };
  const tailM = cmd.match(/^tail -n \d+ '([^']+)'/);
  if (tailM) return { errno: 0, stdout: mockFs[tailM[1]] || "", stderr: "" };
  const chunk = cmd.match(/^printf '%s' '(\S+)' \| base64 -d (>>?) '([^']+\.partial)'$/);
  if (chunk) {
    assert.ok(cmd.length < 50000);
    mockFs[chunk[3]] = (chunk[2] === '>>' ? mockFs[chunk[3]] : '') + Buffer.from(chunk[1], 'base64').toString('binary');
    return {errno: 0};
  }
  const mv = cmd.match(/^mv -f '([^']+\.partial)' '([^']+)'$/);
  if (mv) {
    mockFs[mv[2]] = Buffer.from(mockFs[mv[1]], 'binary').toString('utf8');
    delete mockFs[mv[1]];
    return {errno: 0};
  }
  const writeM = cmd.match(/printf '%s' '([^']+)' \| base64 -d > '([^']+)\.tmp(?:\.\$\$)?' && mv -f/);
  if (writeM) {
    mockFs[writeM[2]] = Buffer.from(writeM[1], "base64").toString("utf8");
    return { errno: 0, stdout: "", stderr: "" };
  }
  if (cmd.startsWith("pm list packages")) {
    return { errno: 0, stdout: "com.miHoYo.hkrpg\ncom.tencent.tmgp.sgame\n", stderr: "" };
  }
  if (cmd.includes("touch ")) {
    return { errno: 0, stdout: "", stderr: "" };
  }
  return { errno: 0, stdout: "", stderr: "" };
};

const sandbox = {
  window: {},
  document: {
    readyState: "complete",
    getElementById: (id) => byId.get(id) || null,
    createElement: (tag) => new MockElement(tag),
    querySelectorAll: (sel) => {
      if (sel === ".tab-btn") return tabBtns;
      if (sel === ".tab-panel") return tabPanels;
      if (sel === ".chip[data-cc]") return ccChips;
      if (sel === 'input[type="range"]') {
        return Array.from(html.matchAll(/<input type="range" id="([^"]+)"/g), m => byId.get(m[1]));
      }
      return [];
    },
    addEventListener: () => {}
  },
  TextEncoder,
  btoa: (s) => Buffer.from(s, "binary").toString("base64"),
  setTimeout: (fn) => { fn(); return 1; },
  clearTimeout: () => {},
  setInterval: () => 1,
  Date,
  Promise,
  console
};
sandbox.window = sandbox;
sandbox.__CP_MOCK_EXEC__ = mockExec;
sandbox.__CP_NO_AUTOPOLL__ = true;

vm.runInNewContext(fs.readFileSync(path.join(webroot,'oplus.js'),'utf8'), sandbox, {filename:'oplus.js'});
vm.runInNewContext(fs.readFileSync(path.join(webroot,'reported.js'),'utf8'),sandbox);
vm.runInNewContext(compat, sandbox, {filename:'compat.js'});
vm.runInNewContext(js, sandbox, { filename: "app.js" });

// Allow microtasks to settle
await new Promise((r) => setTimeout(r, 20));

// Verify Home tab rendering & SVG chart
assert.match(byId.get("version-warning").textContent, /不一致/);
assert.equal(byId.get("m-temp").textContent, "35.2 °C");
assert.equal(byId.get('m-cpu').textContent, '55.7 °C');
byId.get('plot-cpu').dispatch('click');
assert.equal(byId.get('cpu-panel').hidden, false);
assert.equal(byId.get('temp-panel').hidden, true);
assert.match(byId.get('cpu-svg').innerHTML, /M[\d.]+ [\d.]+h0 L[\d.]+ [\d.]+.*var\(--cpu\)/);
assert.match(byId.get('chart-meta').textContent, /最近 30 秒 · 3 个采样点/);
assert.doesNotMatch(byId.get('cpu-svg').innerHTML, /NaN|var\(--wall\)/);
assert.equal(byId.get("m-curr").textContent, "6500 mA");
assert.equal(byId.get('m-voltage').textContent, '4.12 V');
assert.equal(byId.get('m-power').textContent, '26.8 W');
assert.equal(byId.get('charge-mark').hidden, false);
assert.equal(byId.get('m-soc').getAttribute('data-unit'), '%');
assert.equal(byId.get('summary-game').textContent, '关闭');
byId.get('plot-power').dispatch('click');
assert.equal(byId.get('temp-panel').hidden, true);
assert.equal(byId.get('power-panel').hidden, false);
assert.equal(byId.get('plot-power').getAttribute('aria-pressed'), 'true');
byId.get('plot-temp').dispatch('click');
assert.equal(byId.get('temp-panel').hidden, false);
assert.equal(byId.get('power-panel').hidden, true);
assert.ok(byId.get("trend-svg").innerHTML.includes("<path"), "SVG trend chart should render paths");
assert.equal(byId.get("cfg-band").value, "3", "BAND=3 (±0.3C) should populate cleanly");

assert.equal(byId.get('cfg-horizon').value, '90');
assert.match(fs.readFileSync(path.join(webroot, 'index.html'), 'utf8'), /id="cfg-horizon" min="15" max="300" step="1" value="90"/);
// Old configs preserve the existing game switch and acquire compatible defaults.
const confPath = "/data/adb/modules/charge_pilot/config.conf";
const sceneDefaults = {
  BYPASS_AUTO_GAME: "0", GAME_BYPASS_GRACE: "0", GAME_BYPASS_GRACE_SEC: "15", GAME_POLICY: "bypass", GAME_MAX_MA: "2000",
  BYPASS_TEMP_ENABLE: "0", BYPASS_TEMP_ON: "420", BYPASS_TEMP_OFF: "390"
};
function assertSaved(entries) {
  const lines = mockFs[confPath].split("\n");
  for (const [key, value] of Object.entries(entries)) assert.ok(lines.includes(`${key}=${value}`), key);
}
const tideSwitch = byId.get('cfg-shadow');
assert.match(html, /id="cfg-shadow" aria-label="潮汐温控"/);
assert.equal(tideSwitch.checked, false);
assert.equal(byId.get("cfg-bypass-auto").checked, false);
assert.equal(byId.get("cfg-game-grace").checked, false);
assert.equal(byId.get("cfg-bypass-temp-enable").checked, false);
assert.equal(byId.get("cfg-game-policy").value, "bypass");
assert.equal(byId.get("lbl-game-max-ma").textContent, "2000 mA");
assert.equal(byId.get("lbl-bypass-temp-on").textContent, "42.0 °C");
assert.equal(byId.get("lbl-bypass-temp-off").textContent, "39.0 °C");

// One home button sends explicit actions and waits for daemon feedback.
const chargeButton = byId.get("btn-manual-charge");
const runtime = "/data/adb/modules/charge_pilot/runtime/";
assert.equal(chargeButton.textContent, "停止充电");
chargeButton.dispatch("click");
await new Promise((r) => setTimeout(r, 10));
assert.equal(mockFs[runtime + "charge.request"], "stop\n");
assert.equal(chargeButton.disabled, true);
const paused = JSON.parse(mockFs[runtime + "status.json"]);
paused.manual_charge_action = "start";
paused.state = "manual_stop";
mockFs[runtime + "status.json"] = JSON.stringify(paused);
await sandbox.__CP_UI__.pollTelemetry();
assert.equal(chargeButton.textContent, "开始充电");
chargeButton.dispatch("click");
await new Promise((r) => setTimeout(r, 10));
assert.equal(mockFs[runtime + "charge.request"], "start\n");

// Verify Thermal save with CC_BYPASS_THERMAL_WALL=1 and custom wireless wall
byId.get("cfg-cc-bypass-wall").checked = true;
byId.get("cfg-wall-wls-en").checked = true;
byId.get("cfg-wall-wls").value = "415";
byId.get('cfg-horizon').value = '300';
byId.get("btn-save-scenes").dispatch("click");
await new Promise((r) => setTimeout(r, 20));
assert.ok(mockFs["/data/adb/modules/charge_pilot/config.conf"].includes("CC_BYPASS_THERMAL_WALL=1"));
assert.ok(mockFs["/data/adb/modules/charge_pilot/config.conf"].includes("WALL_WIRELESS=415"));

assertSaved({PRED_HORIZON_S: '300', THERMAL_SHADOW: '0'});
tideSwitch.checked = true;
tideSwitch.dispatch('change');
assertSaved({THERMAL_SHADOW: '0'});
byId.get('btn-save-scenes').dispatch('click');
await new Promise(resolve => setImmediate(resolve));
assertSaved({THERMAL_SHADOW: '1', DRY_RUN: '0', CHARGE_MODE: 'thermal'});
tideSwitch.checked = false;
await sandbox.__CP_UI__.loadInitialConfig();
assert.equal(tideSwitch.checked, true);
tideSwitch.checked = false;
tideSwitch.dispatch('change');
// Strategy changes are drafts until the single global save.
byId.get("quick-dry-run").checked = true;
byId.get("quick-dry-run").dispatch("change");
byId.get("quick-bypass-manual").checked = true;
byId.get("quick-bypass-manual").dispatch("change");
byId.get("mode-btn-cc").dispatch("click");
byId.get("exact-max-wired").value = "12.345";
byId.get("exact-max-wired").dispatch("input");
assertSaved({DRY_RUN: "0", BYPASS_MANUAL: "0", CHARGE_MODE: "thermal"});
byId.get("btn-save-scenes").dispatch("click");
await new Promise((r) => setTimeout(r, 20));
assert.ok(mockFs["/data/adb/modules/charge_pilot/config.conf"].includes("DRY_RUN=1"));
assert.ok(mockFs["/data/adb/modules/charge_pilot/config.conf"].includes("BYPASS_MANUAL=1"));

assertSaved({ ...sceneDefaults, FUTURE_KEY: "keep=me", MAX_MA_WIRED: "12345", CHARGE_MODE: "cc", THERMAL_SHADOW: '0' });

// Configure both scenes without changing thermal/night limits.
byId.get("cfg-bypass-temp-enable").checked = true;
byId.get("cfg-bypass-temp-on").value = "432";
byId.get("cfg-bypass-temp-off").value = "398";
byId.get("cfg-bypass-temp-on").dispatch("input");
assert.equal(byId.get("lbl-bypass-temp-on").textContent, "43.2 °C");
assert.equal(byId.get("lbl-bypass-temp-off").textContent, "39.8 °C");
byId.get("cfg-bypass-auto").checked = true;
assert.equal(byId.get("game-grace-duration").hidden, true);
byId.get("cfg-game-grace").checked = true;
byId.get("cfg-game-grace").dispatch("change");
assert.equal(byId.get("game-grace-duration").hidden, false);
const seconds = byId.get("exact-game-grace-sec"), slider = byId.get("cfg-game-grace-sec");
assert.equal(seconds.value, "15");
slider.value = "300"; slider.dispatch("input");
assert.equal(seconds.value, "300");
assert.match(byId.get("summary-game").textContent, /300 秒/);
const savedBefore = mockFs[confPath];
for (const bad of ["", "0", "301", "1.5", "-3"]) {
  seconds.value = bad; seconds.dispatch("input");
  byId.get("btn-save-scenes").dispatch("click");
  await new Promise(setImmediate);
  assert.equal(mockFs[confPath], savedBefore);
}
byId.get("cfg-game-grace").checked = false; byId.get("cfg-game-grace").dispatch("change");
assert.equal(seconds.value, "300");
byId.get("cfg-game-grace").checked = true; byId.get("cfg-game-grace").dispatch("change");
seconds.value = "37"; seconds.dispatch("input");
assert.equal(slider.value, "37");
assert.match(byId.get("summary-game").textContent, /37 秒/);
byId.get("cfg-game-policy").value = "current";
byId.get("cfg-game-max-ma").value = "3000";

// Verify Scenes save with BYPASS_LOW_SOC_GUARD=0
byId.get("cfg-bypass-guard").checked = false;
byId.get("btn-save-scenes").dispatch("click");
await new Promise((r) => setTimeout(r, 10));
assert.ok(mockFs["/data/adb/modules/charge_pilot/config.conf"].includes("BYPASS_LOW_SOC_GUARD=0"));

const customScenes = {
  BYPASS_TEMP_ENABLE: "1", BYPASS_TEMP_ON: "432", BYPASS_TEMP_OFF: "398",
  BYPASS_AUTO_GAME: "1", GAME_BYPASS_GRACE: "1", GAME_BYPASS_GRACE_SEC: "37", GAME_POLICY: "current", GAME_MAX_MA: "3000"
};
assertSaved({ ...customScenes, NIGHT_MAX_MA: "2000", MAX_MA_WIRED: "12345", FUTURE_KEY: "keep=me" });
await sandbox.__CP_UI__.loadInitialConfig();
assert.equal(byId.get("cfg-bypass-temp-enable").checked, true);
assert.equal(byId.get("cfg-game-policy").value, "current");
assert.equal(byId.get("cfg-game-grace").checked, true);
assert.equal(seconds.value, "37");
assert.equal(byId.get('summary-game').textContent, '只限流');
assert.equal(byId.get("lbl-game-max-ma").textContent, "3000 mA");
byId.get("quick-dry-run").checked = false;
byId.get("btn-save-scenes").dispatch("click");
await new Promise(setImmediate);
assertSaved({ ...customScenes, DRY_RUN: "0", FUTURE_KEY: "keep=me" });

// Don't silently accept an empty window or substitute the default time.
const beforeNight = mockFs[confPath];
byId.get('cfg-night-enable').checked = true;
byId.get('cfg-night-start').value = '22:30:00';
for (const end of ['', '22:30']) {
  byId.get('cfg-night-end').value = end;
  byId.get('btn-save-scenes').dispatch('click');
  await new Promise(setImmediate);
  assert.equal(mockFs[confPath], beforeNight);
  assert.match(byId.get('toast').textContent, /夜间/);
}
byId.get('cfg-night-end').value = '06:20:00';
byId.get('btn-save-scenes').dispatch('click');
await new Promise(setImmediate);
assertSaved({NIGHT_ENABLE:'1', NIGHT_START:'22:30', NIGHT_END:'06:20'});

// Reject equal or inverted thresholds on either tab without touching the saved config.
const validConf = mockFs[confPath];
for (const [, id, value] of [
  ["scenes", "cfg-bypass-temp-off", "432"], ["scenes", "cfg-bypass-temp-on", "395"],
  ["scenes", "cfg-bypass-temp-on", "470"], ["thermal", "cfg-hard-cutoff", "430"]
]) {
  byId.get(id).value = value;
  byId.get("btn-save-scenes").dispatch("click");
  await new Promise(setImmediate);
  assert.equal(mockFs[confPath], validConf);
  assert.match(byId.get("toast").textContent, /温度/);
  await sandbox.__CP_UI__.loadInitialConfig();
}

// Disabled bypass must never prevent lowering the independent hard cutoff.
byId.get("cfg-bypass-temp-enable").checked = false;
byId.get("btn-save-scenes").dispatch("click");
await new Promise(setImmediate);
byId.get("cfg-hard-cutoff").value = "420";
byId.get("btn-save-scenes").dispatch("click");
await new Promise(setImmediate);
assertSaved({ HARD_CUTOFF_TEMP: "420", BYPASS_TEMP_ENABLE: "0" });
byId.get("cfg-bypass-temp-enable").checked = true;
byId.get("btn-save-scenes").dispatch("click");
await new Promise(setImmediate);
assertSaved({ HARD_CUTOFF_TEMP: "420", BYPASS_TEMP_ENABLE: "0" });

// State badges and targets come from telemetry, not the higher configured cap.
for (const [state, text, target] of [["bypass_retry", "旁路未生效，等待重试", 1200], ["temp_bypass", "温控旁路中", -1], ["game_cap", "游戏限流中", 1500]]) {
  mockFs[runtime + "status.json"] = JSON.stringify({ ...paused, state, target_ma: target,
    hal: { ...paused.hal, true_bypass: true, pseudo_bypass: false } });
  await sandbox.__CP_UI__.pollTelemetry();
  assert.equal(byId.get("hdr-state-pill").textContent, text);
  assert.equal(byId.get("m-target").textContent, target < 0 ? "—" : `${target} mA`);
}

mockFs[runtime + "status.json"] = JSON.stringify({...paused, state:"bypass_active", applied_bypass:true,
  game_grace_sec:12, game_grace_duration_s:37, reason:"game_bypass_grace", effective_dry_run:false});
await sandbox.__CP_UI__.pollTelemetry();
assert.match(byId.get("hdr-state-pill").textContent, /游戏模拟旁路保持.*12 秒/);
assert.match(byId.get("overview-reason").textContent, /切回游戏/);
assert.match(byId.get("diag-reason").textContent, /12 秒/);
assert.match(byId.get('diag-bypass').children.map(e => e.children[1].textContent).join(' '), /剩余 12 秒 .*共 37 秒/);
mockFs[runtime + 'status.json'] = JSON.stringify({...paused, state:'bypass_retry', reason:'bypass_disable_failed_retry', applied_bypass:true, effective_dry_run:false});
await sandbox.__CP_UI__.pollTelemetry();
assert.match(byId.get('hdr-state-pill').textContent, /关闭失败/);
assert.equal(byId.has("btn-add-game"), false);
assert.ok(byId.has("session-form"));
mockFs[runtime + "status.json"] = JSON.stringify({ ...paused, current_valid: false,
  effective_dry_run: true, ts: Math.floor(Date.now()/1000) });
await sandbox.__CP_UI__.pollTelemetry();
assert.equal(byId.get("overview-state").textContent, "仅观察 · 未控制充电");
assert.equal(byId.get("session-open").disabled, true);
assert.equal(byId.get("m-curr").textContent, "—");
byId.get("session-clear").dispatch("click");
assert.equal(mockFs[runtime + "session.request"], undefined);
mockFs[runtime + "status.json"] = JSON.stringify({ ...paused, ts: Math.floor(Date.now()/1000) });
await sandbox.__CP_UI__.pollTelemetry();
byId.get("session-open").dispatch("click");
assert.equal(byId.get("session-sheet").open, true);
byId.get("session-add").value = "amp";
byId.get("session-add").dispatch("change");
byId.get("session-amp").value = "3.25";
byId.get("session-form").dispatch("submit", {preventDefault() {}});
await new Promise(setImmediate);
assert.equal(mockFs[runtime + "session.request"], "amp_ma=3250\n");
byId.get("session-clear").dispatch("click");
await new Promise(setImmediate);
assert.equal(mockFs[runtime + "session.request"], "clear\n");

// Exact global edits cannot disappear on tab navigation without an explicit choice.
tabBtns[1].dispatch("click");
byId.get("exact-wall-idle").value = "43.7";
byId.get("exact-wall-idle").dispatch("input");
tabBtns[2].dispatch("click");
assert.equal(byId.get("global-leave").open, true);
byId.get("global-leave-cancel").dispatch("click");
await new Promise(setImmediate);
assert.equal(byId.get("tab-thermal").classList.contains("active"), true);
tabBtns[2].dispatch("click");
byId.get("global-leave-discard").dispatch("click");
await new Promise(setImmediate);
assert.equal(byId.get("tab-scenes").classList.contains("active"), true);
assert.equal(byId.get("exact-wall-idle").value, "43");
assert.equal(sandbox.__CP_UI__.parseHistoryCsv("1,35,36,40,4000,5000,56,thermal,wired,16500")[0].power, 16.5);
assert.equal(sandbox.__CP_UI__.parseHistoryCsv("1,35,36,40,4000,5000,56,thermal,wired")[0].power, null);

// Verify Diag tab switch, log viewer, reprobe, and snapshot export
const version = fs.readFileSync(path.join(webroot, '../module.prop'), 'utf8').match(/^version=v(.+)$/m)[1];
const fixture = {...paused, version, night_local_min: 7, night_start: 1350, night_end: 380,
  night_max_ma: 1800, night_in_window: true, night_exception: true, global_wired_ma:25000, hal_wired_max_ma:22000, target_ma:22000,
  state:'bypass_active', source:'wired', screen:'interactive', wired_readback:22000000, thermal_step_ma:-1500,
  pred_signal:'tighten_forecast', control_temp_c:35.7, pred_horizon_s:90, thermal_limit_ma:10000, bypass_result:'enable_failed', want_bypass:true,
  reason:'game_bypass:com.private.app', fg_pkg:'com.private.app', profile_pkg:'com.private.app'};
mockFs[runtime + 'status.json'] = JSON.stringify(fixture);
await sandbox.__CP_UI__.pollTelemetry();
const pairText = el => el.children.map(node => node.textContent).join('：');
const gridText = id => byId.get(id).children.map(pairText).join(' ');
assert.equal(byId.get('version-warning').classList.contains('hidden'), true);
assert.match(gridText('diag-values'), /守护进程时间：00:07.*22:30–06:20.*夜间上限：1800 mA.*应用已设例外/);
assert.match(gridText('diag-values'), /有线全局设置：25000 mA.*有线适配上限：22000 mA.*节点回读：22000 mA/);
assert.match(gridText('diag-thermal'), /90 秒预测：36.1 °C.*温控判定温度：35.7 °C.*预测触发收紧.*本轮步进：-1500 mA/);
assert.match(gridText('diag-thermal'), /处理器温度：55.7 °C.*thermal_zone8 · 3 个有效/);
assert.match(gridText('diag-bypass'), /模拟旁路.*开启失败/);
assert.match(byId.get('diag-limit-note').textContent, /高于/);
assert.equal(byId.get('hdr-state-pill').textContent, '旁路命令失败');
if (process.env.CP_PACKAGED_WEBROOT && !/^wiredPilot=1$/m.test(fs.readFileSync(path.join(webroot, '../module.prop'), 'utf8'))) {
  assert.ok(!byId.has('pilot-panel'));
  assert.doesNotMatch(js, /tide\.request|tide_pilot_|pilotCommand/);
  console.log('PASS: packaged WebUI has no pilot controls');
} else {
  assert.equal(byId.get('pilot-panel').hidden,true);
  const pilot = {...fixture,device:'generic',model:'example',hal:{backend:'override',wired_unit:'mA'},wired_readback:22000,tide_pilot_ready:true,ts:Math.floor(Date.now()/1000),pid:314,source:'wired',state:'thermal',running:true,
    current_valid:true,sample_valid:true,effective_dry_run:false,limit_check:'match',tide_pilot_authorized:false};
  for (const override of [{ts:1},{effective_dry_run:true},{state:'cc'},{source:'wireless'},{tide_pilot_ready:false},{hal:{wired_unit:'uA'}},{}]) {
    mockFs[runtime+'status.json'] = JSON.stringify({...pilot,...override});
    await sandbox.__CP_UI__.pollTelemetry();
    byId.get('pilot-ok').checked = true;
    byId.get('pilot-ok').dispatch('change');
    assert.equal(byId.get('pilot-start').disabled,!!Object.keys(override).length);
  }
  byId.get('pilot-start').dispatch('click');
  await new Promise(setImmediate);
  assert.equal(mockFs[runtime+'tide.request'],`adaptive-v1 314 ${pilot.ts}\n`);
  mockFs[runtime+'status.json'] = JSON.stringify({...pilot,tide_pilot_authorized:true,tide_phase:'pilot',target_ma:3000,tide_cap_ma:3000});
  await sandbox.__CP_UI__.pollTelemetry();
  assert.match(byId.get('pilot-note').textContent,/3000 mA/);
  byId.get('pilot-stop').dispatch('click');
  await new Promise(setImmediate);
  assert.equal(mockFs[runtime+'tide.request'],'stop\n');
  console.log('PASS: explicit wired test, stale and dry-run rejection, status and stop');
}
const mismatch = {...fixture, running:true, ts:Math.floor(Date.now()/1000), state:'night_cap',
  effective_dry_run:false, limit_result:'ok', current_valid:true, target_ma:500, wired_readback:500000, current_ma:2000, limit_mismatch_samples:3};
for (const [extra, visible] of [[{},true], [{current_valid:false},false], [{effective_dry_run:true},false], [{limit_mismatch_samples:2},false], [{limit_mismatch_samples:undefined},false]]) {
  mockFs[runtime + 'status.json'] = JSON.stringify({...mismatch,...extra});
  await sandbox.__CP_UI__.pollTelemetry();
  assert.equal(byId.get('diag-limit-note').textContent.includes('不代表限流生效'),visible);
}
const layers = {...mismatch, limit_writable:true, limit_command:'unchanged', limit_check:'match', limit_effect:'divergent',
  stop_result:'enable_ok', stop_check:'unavailable', bypass_check:'unconfirmed'};
for (const extra of [{}, {running:false}, {sample_valid:false}, {ts:1}]) {
  for (const id of ["diag-values", "diag-bypass"]) byId.get(id).children.length = 0;
  mockFs[runtime + 'status.json'] = JSON.stringify({...layers,...extra});
  await sandbox.__CP_UI__.pollTelemetry();
  if (Object.keys(extra).length) {
    assert.doesNotMatch(gridText('diag-values'), /检测为可写|连续偏高/);
    assert.doesNotMatch(gridText('diag-bypass'), /开启命令成功/);
  } else {
    assert.match(gridText('diag-values'), /检测为可写.*未重写.*节点核对：一致.*连续偏高.*未验证/);
    assert.match(gridText('diag-bypass'), /旁路回读核对：未确认.*开启命令成功.*接口无可靠回读/);
  }
}
for (const [phase, extra, expected] of [
  ['warming', {}, /仅观察 · 采样预热/], ['observe', {}, /仅观察 · 不控制电流/],
  ['control', {}, /模拟限流 · 500 mA/], ['control', {effective_dry_run:true}, /潮汐温控：未确认/],
  ['control', {sample_valid:false}, /潮汐温控：未确认/], ['gap', {sample_valid:false}, /模拟失联保护 · 500 mA/],
  ['rebuild', {}, /模拟恢复预热/], ['locked', {}, /保护锁定/], ['yielded', {}, /已让权/],
  ['constructor', {}, /状态未知/], ['control', {ts:1}, null]
]) {
  byId.get('diag-values').children.length = 0;
  mockFs[runtime+'status.json'] = JSON.stringify({...layers,tide_phase:phase,tide_cap_ma:500,...extra});
  await sandbox.__CP_UI__.pollTelemetry();
  if (expected) assert.match(gridText('diag-values'), expected);
  else assert.doesNotMatch(gridText('diag-values'), /模拟限流/);
}
const nxSample = {...layers,device:'NX729J',model:'NX729J',raw_current:-2000000,
  want_bypass:false,applied_bypass:false,sample_valid:true,hal:{...layers.hal,backend:'override',
  wired_node:'/sys/class/power_supply/battery/input_current_limit',wired_unit:'uA'}};
async function checkLimitView(data) {
  byId.get('diag-values').children.length=0;
  mockFs[runtime+'status.json']=JSON.stringify(data);
  await sandbox.__CP_UI__.pollTelemetry();
  return [gridText('diag-values'),byId.get('diag-limit-note').textContent];
}
const configBeforeDiagnosis = mockFs[confPath];
for (const [patch, expected, warn] of [
  [{},/电池电流连续偏高/,true], [{ts:1},/历史读数/,true], [{sample_valid:false},/采样中断/,true],
  [{stop_unconfirmed:true,effective_dry_run:true},/停充或旁路/,true],
  [{restore_pending:true,effective_dry_run:true},/原设置/,true],
  [{limit_result:'unconfirmed',restore_yielded:true},/限流写入后未确认/,true],
  [{effective_dry_run:true},/仅观察/,false], [{limit_result:'failed'},/限流未完成/,true],
  [{limit_check:undefined,limit_mismatch_samples:undefined},/缺少可核对/,false],
  [{limit_effect:'sample_only'},/尚不能确认实际/,false], [{limit_result:'retained'},/更低/,false],
  [{oplus:{native:{armed:1}},limit_result:'failed'},/原厂档位请求失败/,true],
  [{source:'none'},/未接电源/,false]
]) {
  await checkLimitView({...nxSample,...patch});
  assert.match(byId.get('diag-verdict').textContent,expected);
  assert.equal(byId.get('diag-verdict').classList.contains('warn'),warn);
}
await checkLimitView(null);
assert.match(byId.get('diag-verdict').textContent,/未收到/);
assert.equal(mockFs[confPath],configBeforeDiagnosis);
console.log('PASS: charging verdict prioritizes safety, handles legacy and missing status without changing configuration');
const [nxGrid,nxNote]=await checkLimitView(nxSample);
assert.match(nxGrid,/输入侧上限候选.*500000 · 按 uA 解读.*-2000000.*节点回读：500 mA/);
assert.match(nxNote,/有线回读 500 mA，电池侧 2000 mA.*不能直接比较.*NX729J.*不要按两者比值修改倍率/);
for (const extra of [{device:'NX729JPro',model:'Other'}, {ts:1}, {current_valid:false}, {limit_mismatch_samples:2}, {effective_dry_run:true}]) {
  assert.doesNotMatch((await checkLimitView({...nxSample,...extra}))[1],/NX729J/);
}
const [wirelessGrid,wirelessNote]=await checkLimitView({...nxSample,source:'wireless',wireless_readback:500,
  hal:{...nxSample.hal,wireless_node:'/sys/class/power_supply/wireless/constant_charge_current_max',wireless_unit:'mA'}});
assert.match(wirelessGrid,/恒流设置候选.*500 · 按 mA 解读/);
assert.match(wirelessNote,/无线回读 500 mA/);
for (const [attr,unit] of [['charge_control_limit','mA'],['charge_control_limit_max','uA'],['current_max','?']]) {
  const [grid,note]=await checkLimitView({...nxSample,wired_readback:3,hal:{...nxSample.hal,
    wired_node:'/sys/class/power_supply/battery/'+attr,wired_unit:unit}});
  assert.match(grid,/节点回读：原值 3 · 不换算/);
  assert.doesNotMatch(grid,/回读：3 mA|连续偏高/);
  assert.doesNotMatch(note,/NX729J/);
}
console.log('PASS: NX729J synthetic mismatch, channel-specific units, unknown scale and discrete levels');
mockFs[runtime + 'status.json'] = JSON.stringify({...layers,effective_dry_run:true,limit_result:'unconfirmed',
  limit_command:'sent',limit_check:'unconfirmed',limit_effect:'unknown'});
await sandbox.__CP_UI__.pollTelemetry();
assert.match(gridText('diag-values'), /写入返回成功.*节点核对：未确认.*证据不足/);
assert.match(byId.get('dry-run-banner-text').textContent, /限流写入后回读未确认/);
console.log('PASS: interface, command, readback and physical evidence are separate and live only');
mockFs[runtime + 'status.json'] = JSON.stringify(fixture);
await sandbox.__CP_UI__.pollTelemetry();
console.log('PASS: matching node with higher battery sample is diagnostic only');
mockFs[runtime + 'daemon.log'] += '2026-12-12T06:19:20Z [INFO] state=bypass_active target=1200mA temp=40.6C pred=41.00C soc=70% src=wired dry=0 reason=game_bypass:com.private.app\n' +
  '2026-12-12T06:19:25Z [POLICY] state=thermal src=wired mode=thermal dry=0 target=10000 wall=435 signal=tighten_forecast category=game temp=42.5 pred=45.15 horizon=90 control=43.83 slope=2.2 step=-1500 reason=thermal_tighten_forecast_10000mA\n';
tabBtns[3].dispatch("click");
await new Promise((r) => setTimeout(r, 10));
assert.ok(byId.get("diag-log-box").textContent.includes("ChargePilot started"));
byId.get("btn-reprobe").dispatch("click");
assert.ok(executedCmds.some((c) => c.includes("reprobe.trigger")));
byId.get('export-open').dispatch('click');
assert.equal(byId.get('export-sheet').open, true);
byId.get('diag-include-app').checked = true;
byId.get('export-cancel').dispatch('click');
assert.equal(byId.get('export-sheet').open, false);
byId.get('export-open').dispatch('click');
assert.equal(byId.get('diag-include-app').checked, false);
byId.get("btn-export-diag").dispatch("click");
assert.equal(byId.get('export-sheet').open, false);
await new Promise((r) => setTimeout(r, 20));
const diagKey = Object.keys(mockFs).find((k) => k.startsWith("/sdcard/Download/charge_pilot_diag_"));
assert.ok(diagKey, "diagnostic snapshot file should be exported");
const diagJson = JSON.parse(mockFs[diagKey]);
assert.ok(Array.isArray(diagJson.log_tail) && diagJson.log_tail.length > 0, "diagnostic export should include log_tail");

assert.equal(diagJson.warsaw_check, undefined);
assert.equal(diagJson.versions.match, true);
assert.equal(diagJson.history.length, 3);
assert.equal(diagJson.history[0].power_mw, null);
assert.deepEqual(diagJson.history.map(r=>r.cpu_temp_c), [null,54.1,55.7]);
assert.equal(diagJson.status.cpu_temp_c, 55.7);
assert.equal(diagJson.policy_events.length, 2);
assert.equal(diagJson.status.control_temp_c, 35.7);
assert.equal(diagJson.policy_events[0].control_temp_c, null);
assert.equal(diagJson.policy_events[1].control_temp_c, 43.83);
assert.equal(diagJson.policy_events[1].pred_horizon_s, 90);
assert.equal(diagJson.policy_events[0].target_ma, 1200);
assert.equal(diagJson.policy_events[1].step_ma, -1500);
assert.equal(diagJson.policy_events[1].wall_c, 43.5);
assert.doesNotMatch(mockFs[diagKey], /com\.private|com\.miHoYo/);
assert.equal(byId.get('diag-events').children.length, 2);
const oldHistory = mockFs[runtime + 'history.csv'], oldLog = mockFs[runtime + 'daemon.log'];
mockFs[runtime + 'history.csv'] = oldHistory.repeat(50);
mockFs[runtime + 'daemon.log'] = oldLog.repeat(30);
byId.get('diag-include-app').checked = true;
byId.get('btn-export-diag').dispatch('click');
await new Promise(r => setTimeout(r, 20));
const big = JSON.parse(mockFs[Object.keys(mockFs).filter(k => k.startsWith('/sdcard/Download/charge_pilot_diag_')).at(-1)]);
assert.equal(big.status.fg_pkg, 'com.private.app');
assert.equal(big.history.length, 120);
assert.match(big.history_archive, /^charge_pilot_diag_\d+\.csv\.zst$/);
assert.ok(executedCmds.some(c=>c.includes(big.history_archive+".partial") && c.includes("mv -f")));
assert.equal(big.config.POLL_SEC,"1");
assert.equal(big.policy_events.length, 30);
assert.ok(executedCmds.some(cmd => cmd.includes('.partial')));
assert.equal(byId.get('diag-include-app').checked, false);
const countSnapshots = () => Object.keys(mockFs).filter(k => k.startsWith('/sdcard/Download/charge_pilot_diag_')).length;
for (const [data, source, readback] of [
  ["1 0 0 0 1 0", "wired", "zero"], ["0 1 ? 500000 0 1", "wireless", "positive"],
  ["1 0 500000 0 0 1", "changed", "unknown"], ["? ? 0 0 ? ?", "unknown", "unknown"],
  ["1 1 0 0 1 1", "dual", "unknown"], ["0 0 0 0 0 0", "offline", "unknown"],
  ["1 0 private 0 1 0", undefined, undefined]]) {
  byId.get('export-open').dispatch('click');
  assert.equal(byId.get('diag-warsaw-row').hidden, false);
  assert.equal(byId.get('diag-warsaw').checked, false);
  byId.get('diag-warsaw').checked = true;
  let calls = 0;
  sandbox.__CP_MOCK_EXEC__ = cmd => {
    if (cmd !== "sh '/data/adb/modules/charge_pilot/device-catalog.sh' warsaw-check") return mockExec(cmd);
    ++calls;
    return {errno:0,stdout:'OS4.0.100.1.XHPCNXM\n'+data.split(' ').join('\n')+'\n.\n'};
  };
  byId.get('btn-export-diag').dispatch('click');
  await new Promise(r => setTimeout(r, 20));
  assert.equal(calls, 1);
  const report = JSON.parse(mockFs[Object.keys(mockFs).filter(k => k.startsWith('/sdcard/Download/charge_pilot_diag_')).at(-1)]);
  assert.equal(report.warsaw_check?.source, source);
  assert.equal(report.warsaw_check?.active_readback, readback);
  assert.equal(report.unavailable.includes('warsaw_check'), !source);
}
console.log('PASS: local-only MCA snapshot distinguishes zero, switching, offline, dual and missing data');
const beforeArchiveFailure = countSnapshots();
sandbox.__CP_MOCK_EXEC__ = cmd => cmd.includes('--export-history >') ? {errno:1} : mockExec(cmd);
byId.get('btn-export-diag').dispatch('click');
await new Promise(r => setTimeout(r, 20));
assert.equal(countSnapshots(), beforeArchiveFailure);
assert.match(byId.get('diag-export-state').textContent, /导出失败/);
sandbox.__CP_MOCK_EXEC__ = mockExec;
console.log('PASS: full history sidecar, bounded preview and no success on archive failure');
mockFs[runtime + 'history.csv'] = oldHistory;
mockFs[runtime + 'daemon.log'] = oldLog;
mockFs[runtime + 'status.json'] = JSON.stringify({...fixture, source:'none', state:'unplugged', target_ma:-1});
await sandbox.__CP_UI__.pollTelemetry();
assert.equal(byId.get('m-pred').textContent, '—');
assert.match(byId.get('diag-match').textContent, /未接电/);
assert.match(byId.get('overview-reason').textContent, /低频采样/);
// Verify stale heartbeat detection in WebUI
const staleStatus = JSON.parse(mockFs["/data/adb/modules/charge_pilot/runtime/status.json"]);
staleStatus.ts = Math.floor(Date.now() / 1000) - 600;
mockFs["/data/adb/modules/charge_pilot/runtime/status.json"] = JSON.stringify(staleStatus);
await sandbox.__CP_UI__.pollTelemetry();
assert.ok(byId.get("hdr-state-pill").textContent.includes("心跳超时"), "stale status.json should trigger heartbeat warning");
assert.ok(byId.get("hdr-state-pill").className.includes("danger"), "stale heartbeat pill should use danger style");

assert.equal(byId.get('m-cpu').textContent, '—');
assert.equal(byId.get('diag-thermal').children.map(pairText).filter(t => t.startsWith('CPU 温区：')).at(-1), 'CPU 温区：—');
console.log('PASS: independent CPU live reading, chart, stale status and mixed snapshot');

// A fresh daemon heartbeat must not turn the retained last sample into live measurements.
mockFs[runtime + "status.json"] = JSON.stringify({ ...paused, state: "sensor_missing", current_valid: true,
  ts: Math.floor(Date.now()/1000), wired_readback: 12000000 });
await sandbox.__CP_UI__.pollTelemetry();
assert.equal(byId.get("charge-mark").hidden, true);
for (const id of ["m-temp", "m-cpu", "m-pred", "m-curr", "m-power", "m-voltage", "m-soc", "m-scene", "m-target", "m-wall"]) {
  assert.equal(byId.get(id).textContent, "—", id);
}
assert.equal(byId.get("btn-manual-charge").disabled, true);
assert.equal(byId.get("session-open").disabled, true);
assert.equal(pairText(byId.get("diag-values").children.at(-1)), "电池采样不可用：—");
mockFs[runtime + "status.json"] = JSON.stringify({ ...paused, ts: Math.floor(Date.now()/1000) });
await sandbox.__CP_UI__.pollTelemetry();
assert.equal(byId.get("m-curr").textContent, paused.current_ma + " mA");

// Reject failed/partial and empty reads, even if the bridge later allows writes.
const prior = mockFs[confPath].replace(/DRY_RUN=\d/, "DRY_RUN=1");
mockFs[confPath] = prior;
configReadFailure = true;
assert.equal(await sandbox.__CP_UI__.loadInitialConfig(), false);
const locked = ["btn-save-scenes", "btn-save-override", "btn-auto-nodes"];
for (const id of locked) assert.equal(byId.get(id).disabled, true, id);
assert.equal(byId.get("config-warning").classList.contains("hidden"), false);
byId.get("quick-dry-run").checked = false;
const writesBefore = executedCmds.filter(cmd => cmd.includes("base64 -d")).length;
for (const id of locked) byId.get(id).dispatch("click");
await new Promise(setImmediate);
assert.equal(executedCmds.filter(cmd => cmd.includes("base64 -d")).length, writesBefore);
assert.equal(mockFs[confPath], prior);
configReadFailure = false;
mockFs[confPath] = "# empty configuration\n";
assert.equal(await sandbox.__CP_UI__.loadInitialConfig(), false);
mockFs[confPath] = prior;
byId.get("config-retry").dispatch("click");
await new Promise(setImmediate);
for (const id of locked) assert.equal(byId.get(id).disabled, false, id);
assert.equal(byId.get("config-warning").classList.contains("hidden"), true);
assert.equal(byId.get("quick-dry-run").checked, true);

// Off-dashboard polls only need status; hidden pages do not issue bridge commands.
let countBefore = executedCmds.length;
await sandbox.__CP_UI__.pollTelemetry();
assert.equal(executedCmds.length - countBefore, 1);
assert.match(executedCmds.at(-1), /status.json/);
sandbox.document.hidden = true;
countBefore = executedCmds.length;
await sandbox.__CP_UI__.pollTelemetry();
assert.equal(executedCmds.length, countBefore);
sandbox.document.hidden = false;
// Verify empty history still renders placeholder text in SVG chart
mockFs["/data/adb/modules/charge_pilot/runtime/history.csv"] = "";
tabBtns[0].dispatch("click");
await sandbox.__CP_UI__.pollTelemetry();
assert.ok(byId.get("trend-svg").innerHTML.includes("采样 2 点以上"), "empty history should render placeholder text");

// Local display, explicit opt-in, read-only catalog and minimal report.
assert.ok(!executedCmds.some(c => c.includes('device-catalog.sh')));
const center = byId.get('group-compat');
const key = k => byId.get('compat-'+k);
const tick = () => new Promise(setImmediate);
const fresh = {...fixture, ts:Math.floor(Date.now()/1000), effective_dry_run:true,
  auto_dry_run:true, unverified_device:true, hal:{...fixture.hal,backend:'auto:generic_psy',profile:''}};
async function statusForCompat(s) {
  mockFs[runtime+'status.json']=JSON.stringify(s);
  await sandbox.__CP_UI__.pollTelemetry();
}
for (const [flags,label] of [[{stop_unconfirmed:true},'停充'], [{bypass_unconfirmed:true},'旁路'],
    [{stop_unconfirmed:true,bypass_unconfirmed:true},'停充和旁路']]) {
  await statusForCompat({...fresh,restore_pending:true,...flags});
  assert.ok(byId.get('dry-run-banner-text').textContent.startsWith(label+'状态未确认'));
  assert.equal(byId.get('btn-manual-charge').disabled,true);
}
console.log('PASS: interrupted switch warnings distinguish stop, bypass and both');
await statusForCompat({...fresh,boot_unavailable:true,restore_pending:true});
assert.match(byId.get('dry-run-banner-text').textContent,/启动标识.*尚未确认恢复.*重新探测/);
assert.equal(byId.get('btn-manual-charge').disabled,true);
await statusForCompat({...fresh,restore_pending:true});
assert.match(byId.get('dry-run-banner-text').textContent,/暂停策略/);
await statusForCompat({...fresh,restore_pending:true,running:false});
assert.match(byId.get('dry-run-banner-text').textContent,/守护已停止/);
await statusForCompat({...fresh,restore_yielded:true});
assert.match(byId.get('dry-run-banner-text').textContent,/未覆盖当前值/);
await statusForCompat(fresh);
assert.match(byId.get('dry-run-banner-text').textContent,/强制仅观察/);
assert.equal(byId.get('btn-manual-charge').disabled,true);
assert.equal(byId.get('session-open').disabled,true);
center.open=true;center.dispatch('toggle');await tick();
assert.equal(executedCmds.filter(c=>c.includes('device-catalog.sh')).length,1);
assert.ok(executedCmds.at(-1).endsWith("/device-catalog.sh' info"));
const query = async () => {key('query').dispatch('click');await tick()};
const answer = items => ({errno:0,stdout:JSON.stringify({total:items.length,items,offset:0})});
const row = {device:'warsaw',brand:'Redmi',model:'M332BF',system:'HyperOS',kernel:'6.6.118',
  level:2,wired:'verified',wireless:'unknown',bypass:'configured',stop:'unsupported'};
const unchanged=mockFs[confPath];
lookup=cmd => {
  assert.equal(cmd,"sh '/data/adb/modules/charge_pilot/device-catalog.sh' lookup warsaw");
  return answer([row]);
};
await query();
assert.match(key('records').children[0].textContent,/L2 部分验证/);
assert.match(key('records').children[0].textContent,/真旁路：有配置，待验证/);
assert.match(key('policy').textContent,/强制仅观察/);
assert.equal(mockFs[confPath],unchanged);
lookup=()=>answer([]);await query();assert.match(key('result').textContent,/未收录/);
const myron = {...fresh,device:'myron',model:'25102RKBEC',hal:{...fresh.hal,backend:'auto:xiaomi_mca'}};
for (const [device,model] of sandbox.tideCandidates) {
  await statusForCompat({...fresh,device,model});
  assert.equal(key('level').textContent,'本地候选 · 待验证');
  assert.match(key('policy').textContent,/强制仅观察/);
  assert.equal(byId.get('btn-manual-charge').disabled,true);
}
assert.equal(mockFs[confPath],unchanged);
console.log(`PASS: ${sandbox.tideCandidates.length} offline identities grant no hardware controls`);
await statusForCompat(myron);
await query();
assert.match(key('level').textContent,/本地候选/);
assert.match(key('result').textContent,/不代表未上报/);
assert.match(key('policy').textContent,/强制仅观察/);
for (const [state, expected] of [['consistent',/连续 3 次/],['source',/USB 在线/],
    ['conflict',/原值不一致/],['range',/不作为恢复基线/],['invalid',/格式异常/]]) {
  await statusForCompat({...myron,hal:{...myron.hal,mca_check:state}});
  assert.match(key('policy').textContent,expected);
  assert.match(key('policy').textContent,/强制仅观察/);
  assert.equal(byId.get('btn-manual-charge').disabled,true);
}
assert.equal(mockFs[confPath],unchanged);
console.log('PASS: MCA auto diagnostics are not control grants');
await statusForCompat({...myron,model:'different'});
assert.equal(key('level').textContent,'未匹配配置');
await statusForCompat(fresh);
for (const bad of [answer([{...row,device:'foreign'}]),answer([{...row,level:3}]),
    answer([{...row,wired:'__proto__'}]),{errno:0,stdout:'{'},{errno:28,stdout:''}]) {
  lookup=()=>bad;await query();assert.match(key('result').textContent,/查询失败/);
}
let finish;
lookup=()=>new Promise(resolve=>{finish=resolve});
await query();assert.equal(key('query').disabled,true);
await statusForCompat({...fresh,device:'invalid;echo x'});
finish(answer([row]));await tick();assert.equal(key('result').textContent,'');
assert.equal(key('query').disabled,true);
const beforeInvalid=executedCmds.length;await query();assert.equal(executedCmds.length,beforeInvalid);
await statusForCompat({...fresh,ts:1});
assert.equal(key('query').disabled,true);assert.equal(key('export').disabled,true);
await statusForCompat({...fresh,hal:{...fresh.hal,backend:'override',wired_node:'/sys/private/manual'}});
key('export').dispatch('click');await tick();
const file=Object.keys(mockFs).find(p=>p.startsWith('/sdcard/Download/charge_pilot_compat_'));
assert.ok(file);const report=JSON.parse(mockFs[file]);
assert.equal(report.schema,'tide.compat/3');assert.equal(report.brand,'Redmi');
assert.equal(report.kernel,'6.6.118');assert.deepEqual(report.nodes,{});
assert.doesNotMatch(mockFs[file],/private|fg_pkg|profile_pkg|history|serial|\bpid\b|timestamp|android_id|config|log_tail/);
assert.match(key('saved').textContent,/未上传/);
assert.deepEqual(report.samples,{});
const flagged = {...fresh, restore_pending:true, stop_unconfirmed:true, bypass_unconfirmed:false,
  switch_record:'/private/not-for-export', raw_current:12345678};
await statusForCompat(flagged);
const previewReport = async () => { key('preview').dispatch('click'); await tick(); return JSON.parse(key('json').textContent); };
assert.equal((await previewReport()).schema,'tide.compat/3');
assert.equal(key('alerts').checked,false);
key('alerts').checked=true;key('alerts').dispatch('change');
assert.equal(key('export').disabled,true);
const opted=await previewReport();
assert.match(key('report-privacy').textContent,/不含场景样本，附带所选异常类别/);
assert.equal(opted.schema,'tide.compat/4');
assert.deepEqual(opted.alerts,['restore_pending','stop_unconfirmed']);
assert.doesNotMatch(JSON.stringify(opted),/switch_record|private|12345678|raw_current/);
await statusForCompat({...flagged,bypass_unconfirmed:true});
assert.equal(key('alerts').checked,false);assert.equal(key('json').textContent,'');
await statusForCompat(flagged);
key('alerts').checked=true;key('alerts').dispatch('change');await previewReport();
key('export').dispatch('click');await tick();
assert.ok(Object.entries(mockFs).some(([k,v])=>k.startsWith('/sdcard/Download/charge_pilot_compat_') && v===JSON.stringify(opted)));
assert.equal(key('alerts').checked,false);
await statusForCompat(fresh);assert.equal(key('alerts').disabled,true);
console.log('PASS: optional alert export requires preview, resets on change and excludes private data');
const beforeSampling = executedCmds.filter(c=>c.includes('lookup ')).length;
for (const scene of ['none','wired','wireless']) {
  await statusForCompat({...fresh,source:scene});
  key('scene').value=scene;
  sample=()=>({errno:0,stdout:`mca/wired_chg_curr\twbit\t5000000\nbattery/current_now\tro\t-55000\nusb/current_now\tro\t2300000\nbattery/input_current_limit\twbit\t500000\nbattery/charge_control_limit\tro\t3\nwireless/online\tro\t${scene==='wireless'?1:0}\nusb/online\tro\t${scene==='wired'?1:0}\n.\n`});
  key('sample').dispatch('click');await tick();
}
key('preview').dispatch('click');await tick();
const preview=JSON.parse(key('json').textContent);
assert.deepEqual(Object.keys(preview.samples),['none','wired','wireless']);
assert.deepEqual(preview.samples.wired['usb/online'],['ro','1']);
assert.equal(preview.samples.none['battery/current_now'][1],'-55000');
assert.equal(preview.samples.wired['mca/wired_chg_curr'][1],'5000000');
assert.match(key('report-privacy').textContent,/不自动上传.*3 个场景的原始读数及权限位，不附带异常类别/);
assert.doesNotMatch(JSON.stringify(preview),/不自动上传|运行日志|diag-verdict/);
await statusForCompat({...fresh,ts:1});
assert.equal(key('json').textContent,'');assert.equal(key('export').disabled,true);
await statusForCompat({...fresh,source:'wireless'});
const evidence = key('evidence').textContent;
assert.equal(key('evidence-box').hidden,false);
assert.match(evidence,/单位与正负方向未校准.*不能直接比较/);
assert.match(evidence,/电池侧电流\nbattery\/current_now = -55000/);
assert.match(evidence,/输入侧电流\nusb\/current_now = 2300000/);
assert.match(evidence,/输入限流候选\nbattery\/input_current_limit = 500000 · 有写权限位/);
assert.match(evidence,/可能为档位.*\nbattery\/charge_control_limit = 3/);
assert.match(evidence,/厂商候选.*\nmca\/wired_chg_curr = 5000000/);
assert.doesNotMatch(JSON.stringify(preview),/evidence|限流候选|电池侧/);
assert.doesNotMatch(evidence,/ mA| µA/);
sample=()=>({errno:0,stdout:'usb/online\tro\t1\nwireless/online\tro\t0\n.\n'});
key('sample').dispatch('click');await tick();assert.match(key('progress').textContent,/不符/);
assert.equal(key('evidence').textContent,evidence);
await statusForCompat({...fresh,source:'wireless',sample_valid:false});
assert.equal(key('sample').disabled,true);assert.equal(key('evidence-box').hidden,true);
await statusForCompat({...fresh,source:'wireless'});
sample=()=>new Promise(resolve=>{finish=resolve});
key('sample').dispatch('click');await tick();await statusForCompat({...fresh,source:'wired'});
finish({errno:0,stdout:'wireless/online\tro\t1\n.\n'});await tick();
assert.match(key('progress').textContent,/不符/);assert.equal(key('evidence').textContent,evidence);
await statusForCompat({...fresh,source:'wireless'});
console.log('PASS: read-only current roles, raw units and conflicting or changing source samples');
sample=()=>({errno:0,stdout:'usb/online\tro\t0\n'});
key('sample').dispatch('click');await tick();assert.match(key('progress').textContent,/失败/);
key('preview').dispatch('click');await tick();assert.deepEqual(JSON.parse(key('json').textContent),preview);
key('clear').dispatch('click');assert.equal(key('json').textContent,'');
assert.equal(key('evidence').textContent,'');assert.equal(key('evidence-box').hidden,true);
assert.match(key('report-privacy').textContent,/不含场景样本，不附带异常类别/);
console.log('PASS: local privacy summary follows consent and cleared samples without adding report fields');
key('preview').dispatch('click');await tick();assert.deepEqual(JSON.parse(key('json').textContent).samples,{});
async function collectPair(scene,battery,wireless) {
  await statusForCompat({...fresh,source:scene});
  key('scene').value=scene;
  const rows=[`usb/online\tro\t${scene==='wired'?1:0}`,`wireless/online\tro\t${wireless}`,
    `battery/current_now\tro\t${battery}`,'usb/current_now\tro\t2700000'];
  sample=()=>({errno:0,stdout:rows.join('\n')+'\n.\n'});
  key('sample').dispatch('click');await tick();
  return key('evidence').textContent;
}
assert.match(await collectPair('wired','-2000000',0),/还缺未插电样本/);
assert.match(await collectPair('none','0','?'),/在线信号不足，暂不对照/);
assert.match(await collectPair('none','?',0),/不能用输入电流替代/);
assert.match(await collectPair('none','0',0),/未插电 → 有线：电池侧原值 0 → -2000000/);
assert.match(await collectPair('wireless','800000',1),/未插电 → 无线：电池侧原值 0 → 800000/);
assert.doesNotMatch(JSON.stringify(await previewReport()),/推算倍率|还缺未插电|不能用输入/);
key('clear').dispatch('click');
async function wiredProof(scene,status,node,value) {
  await statusForCompat({...myron,source:scene});
  key('scene').value=scene;
  sample=()=>({errno:0,stdout:`usb/online\tro\t${scene==='wired'?1:0}\nwireless/online\tro\t0\nbattery/status\tro\t${status}\n${node}\twbit\t${value}\n.\n`});
  key('sample').dispatch('click');await tick();
  return key('evidence').textContent;
}
const mca='mca/wired_chg_curr';
await wiredProof('none','Charging',mca,0);
assert.match(key('progress').textContent,/不符/);
await wiredProof('none','Discharging',mca,0);
assert.match(await wiredProof('wired','Full',mca,7000000),/满电或暂停/);
assert.match(await wiredProof('wired','Charging','xm/wired_chg_curr',7000000),/缺少同路径/);
assert.match(await wiredProof('wired','Charging',mca,0),/不能用作恢复基线/);
assert.match(await wiredProof('wired','Charging',mca,7000000),/0 → 7000000 · 读数有变化/);
assert.match(await wiredProof('none','Discharging',mca,7000000),/读数未变/);
assert.doesNotMatch(JSON.stringify(await previewReport()),/有线核对|读数未变/);
key('clear').dispatch('click');
console.log('PASS: paired wired paths, charge state, unchanged and zero readings are diagnostic only');
console.log('PASS: scene pairs require consistent online signals and battery data; local guidance stays private');
await statusForCompat({...fresh,effective_dry_run:false});assert.equal(key('sample').disabled,true);
assert.equal(executedCmds.filter(c=>c.includes('lookup ')).length,beforeSampling);
console.log('PASS: offline compatibility center, catalog validation, stale requests and redacted export');

console.log("PASS: WebUI static checks, zero-CDN audit, stale heartbeat & three-page mock ksu.exec verification!");

assert.equal(byId.get('op-panel').hidden,true);
assert.ok(!html.includes('op-apply') && !html.includes('op-check'));
const op = k => byId.get('op-'+k);
const study = {...fresh,device:'OP5D06L1',model:'PJX110',pid:912,ts:Math.floor(Date.now()/1000),sample_valid:true,
  state:'unplugged',source:'none',battery_status:'Discharging',current_valid:false,raw_current:250,
  hal:{backend:'oplus:pjx110:monitor',caps_mask:0},oplus:{matched:true,fast:0,mmi:1,unit:'unknown',raw_valid:true,
    usb_ua:-1,usb_uv:-1,usb_online:0,limit_ua:-1,usb_status:0,poll_sec:3,estimate_ma:-1,average_ma:-1,check:'idle',counter_uah:2996000}};
const opClick = async k => {op(k).dispatch('click');await tick()};
const originalConfig = mockFs[confPath];
await statusForCompat(study);
assert.equal(op('panel').hidden,false);assert.equal(byId.get('override-details').hidden,true);
assert.equal(byId.get('m-curr').textContent,'250');assert.equal(byId.get('m-power').textContent,'—');
assert.equal(op('schedule').disabled,true);assert.equal(op('charge').textContent,'2996 mAh');
await opClick('extra');assert.match(gridText('op-extra-values'),/cool_down/);
const wiredStudy={...study,state:'thermal',source:'wired',battery_status:'Charging',raw_current:-2300,
  oplus:{...study.oplus,usb_online:1,usb_ua:0,usb_uv:9000000,fast:1,fast_type:106,cool_down:3,otg:1,stable:4,
    plc_status:2,plc_protocol:'VOOC[vooc]',protocol_type:7,slow_pct:50,slow_enable:1,slow_watt:12,soc_enable:1,soc_limit:80,soc_recharge:75,
    estimate_ma:4600,average_ma:4963,window_sec:89,check:'consistent'}};
await statusForCompat(wiredStudy);
assert.match(op('notice').textContent,/仍报告充电/);assert.match(byId.get('m-scene').textContent,/快充标志/);
assert.match(gridText('op-values'),/fast_chg_type：106.*cool_down：3/);
assert.match(gridText('op-values'),/status=2.*VOOC\[vooc\].*50% \/ 12 W.*80%.*75%/);
assert.equal(byId.get('m-power').textContent,'≈ 4.60 A');assert.equal(op('mean').textContent,'4.96 A');
assert.equal(byId.get('m-power-label').textContent,'等效电流估算');
assert.equal(byId.get('btn-manual-charge').disabled,true);assert.equal(byId.get('session-open').disabled,true);
assert.doesNotMatch(gridText('op-values'),/旁路已开启|旁路已关闭|真旁路|106 W|SuperVOOC/);
const observed = {...wiredStudy,oplus:{...wiredStudy.oplus,plc_protocol:'',protocol_type:2}};
await statusForCompat(observed);
assert.match(gridText('op-values'),/2 · 符合 SuperVOOC 特征/);
assert.match(op('auto').textContent,/SuperVOOC/);
assert.match(op('watch').textContent,/暂无可用读数/);
assert.doesNotMatch(gridText('op-values'),/旁路已开启|旁路已关闭|100 W|106 W/);
for (const patch of [{fast:0},{usb_online:0},{fast_type:7}]) {
  op('values').children.length=0; // MockElement.textContent does not remove prior children.
  await statusForCompat({...observed,oplus:{...observed.oplus,...patch}});
  assert.match(gridText('op-values'),/原厂协议码：2/);
  assert.doesNotMatch(gridText('op-values'),/SuperVOOC/);
}
const autoStudy={...observed,oplus:{...observed.oplus,watch:{samples:27,changes:0},adapter_mw:100000,
  vooc_charging:1,chip_soc:66,firmware:'PJX110_15.0.0.860(CN01)'}};
await statusForCompat(autoStudy);
assert.match(op('watch').textContent,/连续 27 次 PLC 回读为 2/);
assert.match(gridText('op-values'),/版本号一致.*适配器标称能力回读：100 W/);
assert.ok(!op('advanced').open && !mockFs[runtime+'pjx110.compare']);
await statusForCompat({...autoStudy,oplus:{...autoStudy.oplus,watch:{samples:28,changes:1,previous:0,soc:67,temp:298}}});
assert.match(op('watch').textContent,/0 → 2.*67%.*29.8/);
key('preview').dispatch('click');await tick();assert.doesNotMatch(key('json').textContent,/adapter_mw|vooc_charging|firmware|watch|860\(CN01\)/);
const nativeBase={ready:true,available:7,armed:0,held:0,blocked:0,result:'idle',ack:0,plc_enum:false};
const nativeStudy={...autoStudy,dry_run_config:false,oplus:{...autoStudy.oplus,native:nativeBase}};
await statusForCompat(nativeStudy);
assert.equal(op('control').hidden,false);assert.equal(op('arm').disabled,true);
assert.match(op('guard').textContent,/旁路已锁定/);
const controlPath=runtime+'pjx110.control0';
await opClick('arm');assert.ok(!mockFs[controlPath]);
op('consent').checked=true;op('consent').dispatch('change');await opClick('arm');
assert.match(mockFs[controlPath],/^v2 912 [0-9]{10} 1 0 0\n$/);
const ack=Number(mockFs[controlPath].split(' ')[2]);
const expStudy={...nativeStudy,auto_dry_run:false,effective_dry_run:false,
 hal:{...nativeStudy.hal,backend:'oplus:pjx110:experimental',caps_mask:64},
 oplus:{...nativeStudy.oplus,native:{...nativeBase,ack,automatic:true,armed:2,held:2,policy_ma:1000,watt:16,vote_ma:1500,result:'readback'}}};
await statusForCompat(expStudy);
assert.equal(op('panel').hidden,false);assert.equal(op('release').hidden,false);assert.equal(op('options').hidden,true);
assert.match(op('feedback').textContent,/实际效果未验证/);assert.equal(op('schedule').disabled,true);
assert.match(byId.get('dry-run-banner-text').textContent,/原生策略/);assert.equal(byId.get('m-target').textContent,'1000 mA');
assert.match(op('step').textContent,/16 W 档.*1500 mA.*低于原厂下限/);
assert.equal(byId.get('session-open').disabled,false);
byId.get('session-open').dispatch('click');assert.ok(byId.get('session-bypass-option').disabled);
assert.ok(!byId.get('session-add-amp').disabled);byId.get('session-cancel').dispatch('click');
await statusForCompat({...nativeStudy,source:'none',oplus:{...nativeStudy.oplus,usb_online:0,native:{...nativeBase,automatic:true}}});
assert.ok(!op('release').hidden && op('options').hidden);assert.match(op('mode').textContent,/暂停/);
await opClick('release');assert.match(mockFs[controlPath],/^v2 912 [0-9]{10} 0 0 0\n$/);
await statusForCompat({...nativeStudy,oplus:{...nativeStudy.oplus,native:{...nativeBase,ack:Number(mockFs[controlPath].split(' ')[2]),result:'disabled_only'}}});
assert.match(op('feedback').textContent,/出厂零参数/);
await statusForCompat({...nativeStudy,oplus:{...nativeStudy.oplus,native:{...nativeBase,ready:false}}});assert.ok(op('options').hidden);
await statusForCompat({...nativeStudy,state:'sensor_missing',sample_valid:false,oplus:{native:{automatic:true,held:2,result:'restore_pending'}}});
assert.ok(!op('control').hidden && !op('release').hidden && op('options').hidden && op('card').hidden);
assert.match(op('feedback').textContent,/恢复待确认/);
console.log('PASS: PJX110 opt-in, locked PLC, current step, unplugged revoke, acknowledgement, release and fallback');
const ota861={...nativeStudy,oplus:{...nativeStudy.oplus,firmware:'PJX110_15.0.0.861(CN01)',plc_protocol:'VOOC[vooc]',plc_status:2}};
const otaState = native => statusForCompat({...ota861,oplus:{...ota861.oplus,native:{...nativeBase,...native}}});
await otaState({available:0,checking:7});
assert.match(op('guard').textContent,/连续两次读数/);assert.ok(op('options').hidden);
await otaState({available:3, incompatible:4});
assert.match(op('guard').textContent,/\.861 实验兼容/);assert.match(op('guard').textContent,/原值不适合恢复：上限/);
assert.ok(!op('options').hidden);assert.match(op('guard').textContent,/可用接口：MMI、慢充/);
await otaState({available:0,readonly:1,unreadable:6});
assert.match(op('guard').textContent,/无写入权限：MMI/);assert.match(op('guard').textContent,/状态不允许：慢充、上限/);
await otaState({available:15,plc_enum:true});assert.match(op('guard').textContent,/可用接口：MMI、慢充、上限、PLC/);assert.ok(!op('consent').checked);
await statusForCompat({...ota861,oplus:{...ota861.oplus,firmware:'PJX110_15.0.0.862(CN01)'}});
assert.ok(op('options').hidden);assert.match(op('guard').textContent,/固件未匹配/);
console.log('PASS: .861 readiness and per-interface diagnostics; .862 stays locked');
await statusForCompat(wiredStudy);
key('scene').value='none';sample=()=>({errno:0,stdout:'usb/online\tro\t1\n.\n'});
key('sample').dispatch('click');await tick();assert.match(key('progress').textContent,/不符/);
for(const patch of [{source:'wireless'},{battery_status:'Full'},{raw_current:25},{raw_current:-2300000},
    {oplus:{...wiredStudy.oplus,check:'inconclusive'}},{oplus:{...wiredStudy.oplus,usb_online:0}},
    {oplus:{...wiredStudy.oplus,raw_valid:false}},{oplus:{...wiredStudy.oplus,stable:2}}]) {
  await statusForCompat({...wiredStudy,...patch});
  assert.equal(byId.get('m-power').textContent,'—');assert.equal(op('mean').textContent,'—');
}
for (const patch of [{ts:1},{ts:study.ts-20},{ts:study.ts+100},{state:'sensor_missing'},{sample_valid:false},
    {running:false},{model:'NX729J'},{device:'warsaw'},{version:'1.3.0-dev.2'},{auto_dry_run:false},
    {effective_dry_run:false},{hal:{...study.hal,caps_mask:1}}]) {
  await statusForCompat({...wiredStudy,...patch});assert.equal(op('panel').hidden,true);assert.equal(op('card').hidden,true);
}
await statusForCompat(wiredStudy);await opClick('open');assert.equal(op('panel').open,true);
await opClick('schedule');
const req=mockFs[runtime+'pjx110.compare'];assert.match(req,/^912 [0-9]{10}\n$/);
const when=Number(req.split(' ')[1]);assert.ok(when>=study.ts+50&&when<=study.ts+72);
assert.match(op('schedule').textContent,/等待/);assert.equal(op('times').hidden,true);
const op_comparison={on:when,state:'running',phases:[]};
await statusForCompat({...wiredStudy,op_comparison});assert.equal(op('times').hidden,false);assert.match(op('times').textContent,/手动开/);
assert.match(op('schedule').textContent,/取消/);
const phases=[-2798,-640,-3279].map((raw,i)=>({raw,sec:30,states:1,n:11,temp:322,soc:63,cool:i===1?3:-2,type:106,delta_uah:i===1?8000:24000}));
await statusForCompat({...wiredStudy,op_comparison:{on:when,state:'complete',phases}});
assert.equal(op('compare').hidden,false);assert.match(op('result').textContent,/计划标签/);
assert.equal(op('rows').children[1].children[2].textContent,'-640');assert.equal(op('rows').children[2].children[2].textContent,'+8000');
assert.doesNotMatch(op('result').textContent,/三段 PLC 回读相同/);
await statusForCompat({...observed,op_comparison:{on:when,state:'complete',phases:phases.map(p=>({...p,plc_status:2}))}});
assert.match(op('result').textContent,/三段 PLC 回读相同/);
key('preview').dispatch('click');await tick();assert.doesNotMatch(key('json').textContent,/delta_uah|op_comparison|cool_down|estimate_ma|counter_uah/);
await opClick('schedule');assert.equal(mockFs[runtime+'pjx110.compare'],'912 0\n');
await statusForCompat(wiredStudy);assert.equal(op('compare').hidden,true);
await statusForCompat({...wiredStudy,op_comparison:{on:when,state:'timing',phases}});
assert.equal(op('compare').hidden,true);assert.match(op('result').textContent,/无效/);
await statusForCompat(study);assert.equal(mockFs[confPath],originalConfig);
assert.ok(!executedCmds.some(cmd=>cmd.includes('CurrentCheck')||cmd.includes('pjx110.unit')));
console.log('PASS: PJX110 estimates isolated, zero USB, source/expiry guards, schedule ack, results and privacy');

// Check actual manager timeouts and stale callbacks, independent of the Promise test hook.
const oldSet=sandbox.setTimeout, oldClear=sandbox.clearTimeout;
const deadlines=new Map(), pending=[];
sandbox.setTimeout=(fn,ms)=>{deadlines.set(fn,ms);return fn};sandbox.clearTimeout=fn=>deadlines.delete(fn);
sandbox.ksu={exec(cmd,opts,cb){pending.push({cmd,cb,done:sandbox[cb]})}};
async function startBridgeCheck() {
  delete sandbox.__CP_MOCK_EXEC__;
  try { await opClick('extra'); } finally { sandbox.__CP_MOCK_EXEC__=mockExec; }
}
await startBridgeCheck();assert.equal(op('extra').disabled,true);await startBridgeCheck();assert.equal(pending.length,1);
const timeout=[...deadlines].find(([,ms])=>ms===15000)[0];timeout();await tick();
assert.equal(op('extra').disabled,false);assert.match(op('extra-note').textContent,/超时/);assert.equal(sandbox[pending[0].cb],undefined);
await startBridgeCheck();pending[1].done(0,'battery/battery_fcc\tro\t4778\n.\n','');await tick();
pending[0].done(3,'','');await tick();assert.match(gridText('op-extra-values'),/4778/);
await startBridgeCheck();await statusForCompat({...study,pid:913});pending[2].done(0,'battery/battery_fcc\tro\t4222\n.\n','');await tick();
assert.doesNotMatch(gridText('op-extra-values'),/4222/);assert.equal(op('extra').disabled,false);
await statusForCompat(wiredStudy);const expiry=[...deadlines].find(([,ms])=>ms>0&&ms<=15000)[0];
sandbox.__CP_UI__.state.status.ts=1;expiry();assert.equal(op('card').hidden,true);assert.equal(byId.get('m-power').textContent,'—');
await statusForCompat(fixture);assert.equal(op('card').hidden,true);assert.equal(byId.get('m-power-label').textContent,'电池净功率');
assert.equal(byId.get('override-details').hidden,false);
sandbox.setTimeout=oldSet;sandbox.clearTimeout=oldClear;delete sandbox.ksu;
console.log('PASS: PJX110 manager busy, timeout, callback cleanup, restart, expiry and other brands');

// Exercise the real history renderer with mixed legacy and current CSV rows.
{
  const hist = name => byId.get(`hist-${name}`);
  hist('select').add = option => hist('select').append(option);
  const window = {};
  vm.runInNewContext(historyJs, {window, document: sandbox.document, Option: class {} });
  const suffixes = ['', ',,off,,,,', 'on,screen,warming,,,,',
    'on,screen,ready,1750,1.2,0.3,0,50.1', 'on,screen,ready,1800,1.2,0.3,0,51.2',
    'on,screen,paused,,,,,', 'on,screen,ready,1600,1.2,0.3,1,52.3'];
  const rows = suffixes.map((extra, i) => `${100+i},38,39,40,1500,2000,50,thermal,wired,6000` +
    (extra ? `,4000,0,0,observe,${extra}` : ''));
  let profile;
  const panel = window.mountHistory({moddir: '/mock', exec: async cmd => {
    if (cmd.endsWith("'list:0'")) return {stdout: '512,1\n1:2:3,100,106,0,50,50,38,6000,7'};
    if (cmd.endsWith("'profile'")) return {stdout: `source,scene,from_c,samples,windows,stable,low_ma,high_ma,mean_ma\n${profile}`};
    if (cmd.endsWith("'profile-reset-confirmed'")) return {stdout: ''};
    assert.ok(cmd.endsWith("'rows:1:2:3:0:7'"), cmd);
    return {stdout: rows.join('\n')};
  }});
  panel.open();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(hist('detail').hidden, false, hist('status').textContent);
  hist('compare').dispatch('click');
  assert.match(hist('point').textContent, /潮汐建议 1.600A（建议可用）.*疑似外部加热/);
  assert.match(hist('point').textContent, /处理器温度 52.3°C/);
  const cpuPath = hist('charts').innerHTML.match(/stroke="var\(--cpu\)"[^>]* d="([^"]*)"/)[1];
  assert.equal(cpuPath.replace(/[^ML]/g, ''), 'MLM');
  assert.doesNotMatch(hist('charts').innerHTML, /NaN/);
  const pathData = hist('charts').innerHTML.match(/stroke="var\(--power\)"[^>]* d="([^"]*)"/)[1];
  assert.equal(pathData.replace(/[^ML]/g, ''), 'MLM', 'paused sample breaks the suggestion line');
  for (const [index, state] of [[0,'旧记录'], [1,'未启用'], [2,'预热中'], [5,'已暂停']]) {
    hist('slider').value = index;
    hist('slider').oninput();
    assert.ok(hist('point').textContent.includes(`潮汐建议 —（${state}）`));
    assert.match(hist('point').textContent, /处理器温度 —/);
  }
  hist('compare').dispatch('click');
  assert.doesNotMatch(hist('point').textContent, /潮汐建议/);
  console.log('PASS: Tide opt-in, legacy samples and comparison gaps');

  const pick = i => { hist('slider').value = i; hist('slider').oninput(); };
  async function aggregate(data) {
    profile = data;
    hist('learn').dispatch('click');
    await new Promise(resolve => setImmediate(resolve));
  }
  const good = 'wired,screen,38,915,15,12,1500,2000,1750';
  hist('compare').dispatch('click');
  pick(3);
  assert.equal(hist('reference').hidden, true);
  for (const bad of [good.replace('wired','wireless'), good.replace('screen','game'),
      good.replace(',38,',',40,'), good.replace('15,12,','15,11,'), good.replace('15,12,','9,9,'),
      good.replace('2000','2001'), good.replace('1750',''), good.replace('915','60')]) {
    await aggregate(bad);
    assert.equal(hist('reference').hidden, true, bad);
  }
  await aggregate(good);
  assert.match(hist('reference').textContent, /12 个稳定窗均值 1750 mA.*-250 mA/);
  for (const index of [0,1,2,5,6]) {
    pick(index);
    assert.equal(hist('reference').hidden, true);
  }
  pick(4);
  assert.equal(hist('reference').hidden, false);
  hist('learn-reset').dispatch('click');
  await new Promise(resolve => setImmediate(resolve));
  pick(3);
  assert.equal(hist('reference').textContent, '');
  assert.match(hist('point').textContent, /潮汐建议 1.750A/);
  console.log('PASS: local reference requires matching scene, supply, band and stable evidence; reset clears only reference');
}
