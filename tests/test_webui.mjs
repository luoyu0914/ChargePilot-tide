#!/usr/bin/env node
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const webroot = path.resolve(__dirname, "../module/webroot");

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
    this.style = {};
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
    temp_c: 35.2,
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
    "1003,33.5,34.2,43.0,6800,12000,61,thermal,wired\n" +
    "1006,34.1,35.0,43.0,6500,12000,62,thermal,wired\n",
  "/data/adb/modules/charge_pilot/runtime/daemon.log": "2026-12-02T00:00:00Z [INFO] ChargePilot started\n"
};

const executedCmds = [];
let configReadFailure = false;
let sample = () => ({errno:1,stdout:""});
let lookup = () => ({errno:1,stdout:''});
const mockExec = (cmd) => {
  executedCmds.push(cmd);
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

vm.runInNewContext(compat, sandbox, {filename:'compat.js'});
vm.runInNewContext(js, sandbox, { filename: "app.js" });

// Allow microtasks to settle
await new Promise((r) => setTimeout(r, 20));

// Verify Home tab rendering & SVG chart
assert.match(byId.get("version-warning").textContent, /不一致/);
assert.equal(byId.get("m-temp").textContent, "35.2 °C");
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

assertSaved({PRED_HORIZON_S: '300'});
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

assertSaved({ ...sceneDefaults, FUTURE_KEY: "keep=me", MAX_MA_WIRED: "12345", CHARGE_MODE: "cc" });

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
assert.match(gridText('diag-bypass'), /模拟旁路.*开启失败/);
assert.match(byId.get('diag-limit-note').textContent, /高于/);
assert.equal(byId.get('hdr-state-pill').textContent, '旁路命令失败');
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

assert.equal(diagJson.versions.match, true);
assert.equal(diagJson.history.length, 3);
assert.equal(diagJson.history[0].power_mw, null);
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
assert.equal(big.policy_events.length, 30);
assert.ok(executedCmds.some(cmd => cmd.includes('.partial')));
assert.equal(byId.get('diag-include-app').checked, false);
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

// A fresh daemon heartbeat must not turn the retained last sample into live measurements.
mockFs[runtime + "status.json"] = JSON.stringify({ ...paused, state: "sensor_missing", current_valid: true,
  ts: Math.floor(Date.now()/1000), wired_readback: 12000000 });
await sandbox.__CP_UI__.pollTelemetry();
assert.equal(byId.get("charge-mark").hidden, true);
for (const id of ["m-temp", "m-pred", "m-curr", "m-power", "m-voltage", "m-soc", "m-scene", "m-target", "m-wall"]) {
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
const beforeSampling = executedCmds.filter(c=>c.includes('lookup ')).length;
for (const scene of ['none','wired','wireless']) {
  key('scene').value=scene;
  sample=()=>({errno:0,stdout:`mca/wired_chg_curr\twbit\t5000000\nbattery/current_now\tro\t-55000\nusb/online\tro\t${scene==='wired'?1:0}\n.\n`});
  key('sample').dispatch('click');await tick();
}
key('preview').dispatch('click');await tick();
const preview=JSON.parse(key('json').textContent);
assert.deepEqual(Object.keys(preview.samples),['none','wired','wireless']);
assert.deepEqual(preview.samples.wired['usb/online'],['ro','1']);
assert.equal(preview.samples.none['battery/current_now'][1],'-55000');
assert.equal(preview.samples.wired['mca/wired_chg_curr'][1],'5000000');
sample=()=>({errno:0,stdout:'usb/online\tro\t0\n'});
key('sample').dispatch('click');await tick();assert.match(key('progress').textContent,/失败/);
key('preview').dispatch('click');await tick();assert.deepEqual(JSON.parse(key('json').textContent),preview);
key('clear').dispatch('click');assert.equal(key('json').textContent,'');
key('preview').dispatch('click');await tick();assert.deepEqual(JSON.parse(key('json').textContent).samples,{});
await statusForCompat({...fresh,effective_dry_run:false});assert.equal(key('sample').disabled,true);
assert.equal(executedCmds.filter(c=>c.includes('lookup ')).length,beforeSampling);
console.log('PASS: offline compatibility center, catalog validation, stale requests and redacted export');

console.log("PASS: WebUI static checks, zero-CDN audit, stale heartbeat & three-page mock ksu.exec verification!");
