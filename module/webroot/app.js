(function () {
  "use strict";

  var MODDIR = "/data/adb/modules/charge_pilot";
  var CONF_PATH = MODDIR + "/config.conf";
  var GAMES_PATH = MODDIR + "/games.list";
  var STATUS_PATH = MODDIR + "/runtime/status.json";
  var HISTORY_PATH = MODDIR + "/runtime/history.csv";
  var LOG_PATH = MODDIR + "/runtime/daemon.log";
  var REPROBE_PATH = MODDIR + "/runtime/reprobe.trigger";

  var state = {
    config: {},
    games: [],
    status: null,
    history: [],
    installedPkgs: [],
    cbSeq: 0
  };

  function $(id) {
    return document.getElementById(id);
  }

  function showToast(msg) {
    var el = $("toast");
    if (!el) return;
    el.textContent = msg;
    el.classList.remove("hidden");
    clearTimeout(showToast._timer);
    showToast._timer = setTimeout(function () {
      el.classList.add("hidden");
    }, 2400);
  }

  function execCmd(cmd, timeoutMs = 0) {
    if (typeof window.__CP_MOCK_EXEC__ === "function") {
      return Promise.resolve(window.__CP_MOCK_EXEC__(cmd));
    }
    if (typeof window.ksu !== "undefined" && typeof window.ksu.exec === "function") {
      return new Promise(function (resolve) {
        var cbName = "__cp_cb_" + Date.now() + "_" + (++state.cbSeq);
        // A shell timeout does not guarantee that the manager calls back.
        let timer, settled = false;
        function finish(errno, stdout, stderr) {
          if (settled) return;
          settled = true;
          clearTimeout(timer);
          try {
            delete window[cbName];
          } catch (e) {
            window[cbName] = undefined;
          }
          resolve({
            errno: Number(errno) || 0,
            stdout: stdout == null ? "" : String(stdout),
            stderr: stderr == null ? "" : String(stderr)
          });
        }
        window[cbName] = finish;
        if (timeoutMs > 0) timer = setTimeout(() => finish(124, "", "bridge_timeout"), timeoutMs);
        try {
          window.ksu.exec(cmd, "{}", cbName);
        } catch (err) {
          finish(1, "", String(err));
        }
      });
    }
    return Promise.resolve({ errno: 127, stdout: "", stderr: "ksu.exec unavailable" });
  }

  function toBase64(text) {
    var bytes = new TextEncoder().encode(text);
    var bin = "";
    for (var i = 0; i < bytes.length; i++) {
      bin += String.fromCharCode(bytes[i]);
    }
    return btoa(bin);
  }

  var writeQueue = Promise.resolve();

  function writeFileAtomic(path, content, timeoutMs = 0) {
    var b64 = toBase64(content);
    var dir = path.slice(0, path.lastIndexOf("/"));
    var cmd =
      "mkdir -p '" + dir + "' && printf '%s' '" + b64 + "' | base64 -d > '" + path + ".tmp.$$' && mv -f '" + path + ".tmp.$$' '" + path + "'";
    const send = () => execCmd(cmd, timeoutMs);
    writeQueue = writeQueue.then(send, send);
    return writeQueue;
  }

  function parseConfigText(txt) {
    var cfg = {
      DRY_RUN: "0", THERMAL_SHADOW: "0",
      CHARGE_MODE: "thermal",
      POLL_SEC: "1",
      UNPLUG_POLL_SEC: "15",
      WALL_IDLE: "430",
      WALL_SCREEN_ON: "400",
      WALL_WIRELESS: "0",
      BAND: "10",
      PRED_HORIZON_S: "90",
      HARD_CUTOFF_TEMP: "470",
      MAX_MA_WIRED: "12000",
      MAX_MA_SCREEN_ON: "6000",
      MAX_MA_WIRELESS: "5000",
      MIN_SAFE_MA: "1000",
      CC_MA: "6000",
      CC_BYPASS_THERMAL_WALL: "0",
      BYPASS_MANUAL: "0",
      BYPASS_AUTO_GAME: "1",
      GAME_BYPASS_GRACE: "0",
      GAME_BYPASS_GRACE_SEC: "15",
      GAME_POLICY: "bypass",
      GAME_MAX_MA: "2000",
      BYPASS_TEMP_ENABLE: "0",
      BYPASS_TEMP_ON: "420",
      BYPASS_TEMP_OFF: "390",
      BYPASS_LOW_SOC_GUARD: "1",
      BYPASS_MIN_SOC: "20",
      BYPASS_PSEUDO_MA: "1200",
      SOC_LIMIT_ENABLE: "0",
      SOC_MAX: "80",
      SOC_MIN: "70",
      SOC_PREFER_BYPASS: "1",
      SOC_MIN_HOLD_SEC: "300",
      NIGHT_ENABLE: "0",
      NIGHT_START: "23:00",
      NIGHT_END: "07:00",
      NIGHT_MAX_MA: "2000",
      HAL_OVERRIDE_ENABLE: "0",
      HAL_WIRED_NODE: "",
      HAL_WIRED_UNIT: "uA",
      HAL_WIRELESS_NODE: "",
      HAL_WIRELESS_UNIT: "uA",
      HAL_STOP_NODE: "",
      HAL_STOP_ON_VAL: "0",
      HAL_STOP_OFF_VAL: "1",
      HAL_STOP_IS_BYPASS: "0"
    };
    var lines = String(txt || "").split(/\r?\n/);
    for (var i = 0; i < lines.length; i++) {
      var line = lines[i].trim();
      if (!line || line.charAt(0) === "#") continue;
      var idx = line.indexOf("=");
      if (idx <= 0) continue;
      var k = line.slice(0, idx).trim();
      var v = line.slice(idx + 1).trim();
      if (!v.startsWith('"') && !v.startsWith("'")) v = v.split("#", 1)[0].trim();
      if ((v.startsWith('"') && v.endsWith('"')) || (v.startsWith("'") && v.endsWith("'"))) {
        v = v.slice(1, -1);
      }
      cfg[k] = v;
    }
    cfg.POLL_SEC = "1";
    return cfg;
  }

  function serializeConfig(cfg) {
    var keys = Object.keys(cfg);
    var out = ["# ChargePilot configuration (hot-reloaded by charged)"];
    for (var i = 0; i < keys.length; i++) {
      var k = keys[i];
      var v = cfg[k] == null ? "" : String(cfg[k]);
      out.push(k + "=" + v);
    }
    return out.join("\n") + "\n";
  }

  function parseGamesText(txt) {
    var list = [];
    var seen = {};
    var lines = String(txt || "").split(/\r?\n/);
    for (var i = 0; i < lines.length; i++) {
      var line = lines[i].replace(/#.*/, "").trim();
      if (!line || seen[line]) continue;
      if (/^[a-zA-Z0-9._-]+$/.test(line) && line.indexOf(".") > 0) {
        seen[line] = true;
        list.push(line);
      }
    }
    return list;
  }

  function parseHistoryCsv(txt) {
    var rows = [];
    var lines = String(txt || "").trim().split(/\r?\n/);
    for (var i = 0; i < lines.length; i++) {
      var cols = lines[i].split(",");
      if (cols.length < 7 || !/^\d+$/.test(cols[0])) continue;
      if ([1, 5, 6].some(k => !cols[k].trim() || !Number.isFinite(Number(cols[k])))) continue;
      const sample = k => cols[k]?.trim() && Number.isFinite(Number(cols[k])) ? Number(cols[k]) : null;
      rows.push({
        ts: Number(cols[0]), state: cols[7] || null, source: cols[8] || null,
        temp: Number(cols[1]) || 0, cpu: cpuTemp(sample(21)),
        pred: cols[8] === "none" ? null : sample(2),
        wall: cols[8] === "none" ? null : sample(3),
        curr: cols[4] && Number.isFinite(Number(cols[4])) ? Number(cols[4]) : null,
        target: Number(cols[5]) || 0,
        soc: Number(cols[6]) || 0,
        power: cols.length > 9 && cols[9].trim() !== "" && Number.isFinite(Number(cols[9])) ? Number(cols[9]) / 1000 : null
      });
    }
    return rows.slice(-120);
  }

  function formatDeci(val) {
    return (Number(val) / 10).toFixed(1) + " °C";
  }

  function syncLabels() {
    $("lbl-wall-idle").textContent = formatDeci($("cfg-wall-idle").value);
    $("lbl-wall-screen").textContent = formatDeci($("cfg-wall-screen").value);
    var wlsEn = $("cfg-wall-wls-en").checked;
    $("field-wall-wls").classList.toggle("hidden", !wlsEn);
    $("lbl-wall-wls").textContent = wlsEn ? formatDeci($("cfg-wall-wls").value) : "跟随亮息屏";
    $("lbl-band").textContent = "±" + formatDeci($("cfg-band").value);
    $("lbl-horizon").textContent = $("cfg-horizon").value + " 秒";
    $("lbl-hard-cutoff").textContent = formatDeci($("cfg-hard-cutoff").value);
    $("lbl-max-wired").textContent = $("cfg-max-wired").value + " mA";
    $("lbl-max-screen").textContent = $("cfg-max-screen").value + " mA";
    $("lbl-max-wls").textContent = $("cfg-max-wls").value + " mA";
    $("lbl-min-safe").textContent = $("cfg-min-safe").value + " mA";
    $("lbl-cc-ma").textContent = $("cfg-cc-ma").value + " mA";
    $("lbl-bypass-temp-on").textContent = formatDeci($("cfg-bypass-temp-on").value);
    $("lbl-bypass-temp-off").textContent = formatDeci($("cfg-bypass-temp-off").value);
    $("lbl-game-max-ma").textContent = $("cfg-game-max-ma").value + " mA";
    $("lbl-bypass-min-soc").textContent = $("cfg-bypass-min-soc").value + " %";
    $("lbl-bypass-ma").textContent = $("cfg-bypass-ma").value + " mA";
    $("lbl-soc-max").textContent = $("cfg-soc-max").value + " %";
    $("lbl-soc-min").textContent = $("cfg-soc-min").value + " %";
    $("lbl-soc-hold").textContent = $("cfg-soc-hold").value + " 秒";
    $("lbl-night-ma").textContent = $("cfg-night-ma").value + " mA";
    settingSummaries();
  }

  function settingSummaries() {
    const val = key => $("cfg-" + key).value;
    const enabled = key => $("cfg-" + key).checked;
    $("summary-heat").textContent = "亮屏 " + formatDeci(val("wall-screen"));
    $("summary-current").textContent = "有线 " + Number(val("max-wired")) / 1000 + " A";
    $("summary-soc").textContent = enabled("soc-enable") ? val("soc-min") + "–" + val("soc-max") + "%" : "关闭";
    $("summary-night").textContent = enabled("night-enable") ? val("night-start") + "–" + val("night-end") : "关闭";
    $("game-grace-duration").hidden = !enabled("game-grace");
    $("summary-game").textContent = !enabled("bypass-auto") ? "关闭" : val("game-policy") === "current" ? "只限流" :
      enabled("game-grace") ? "旁路 · 保持 " + val("game-grace-sec") + " 秒" : "游戏旁路";
  }

  var globalMode = "thermal", globalBaseline = "", globalSaving = false;
  var exactScales = {"wall-idle":10,"wall-screen":10,"wall-wls":10,band:10,"hard-cutoff":10,
    "max-wired":1000,"max-screen":1000,"max-wls":1000,"min-safe":1000,"cc-ma":1000,
    "bypass-temp-on":10,"bypass-temp-off":10,"game-grace-sec":1,"game-max-ma":1000,"bypass-ma":1000,"night-ma":1000};
  function showGlobalMode(mode) {
    globalMode = mode === "cc" ? "cc" : "thermal";
    $("mode-btn-thermal").classList.toggle("active", globalMode === "thermal");
    $("mode-btn-cc").classList.toggle("active", globalMode === "cc");
    $("mode-btn-thermal").setAttribute("aria-pressed", String(globalMode === "thermal"));
    $("mode-btn-cc").setAttribute("aria-pressed", String(globalMode === "cc"));
  }
  function syncExact(key) { $("exact-"+key).value = String(Number($("cfg-"+key).value) / exactScales[key]); }
  function populateConfigUI(cfg) {
    $("cfg-shadow").checked = cfg.THERMAL_SHADOW === "1";
    $("quick-dry-run").checked = cfg.DRY_RUN === "1";
    $("quick-bypass-manual").checked = cfg.BYPASS_MANUAL === "1";

    showGlobalMode(cfg.CHARGE_MODE);

    $("cfg-wall-idle").value = cfg.WALL_IDLE || "430";
    $("cfg-wall-screen").value = cfg.WALL_SCREEN_ON || "400";
    var wlsVal = Number(cfg.WALL_WIRELESS || "0");
    $("cfg-wall-wls-en").checked = wlsVal >= 300;
    $("cfg-wall-wls").value = wlsVal >= 300 ? String(wlsVal) : "410";
    $("cfg-band").value = cfg.BAND || "10";
    $("cfg-horizon").value = cfg.PRED_HORIZON_S || "90";
    $("cfg-hard-cutoff").value = cfg.HARD_CUTOFF_TEMP || "470";

    $("cfg-max-wired").value = cfg.MAX_MA_WIRED || "12000";
    $("cfg-max-screen").value = cfg.MAX_MA_SCREEN_ON || "6000";
    $("cfg-max-wls").value = cfg.MAX_MA_WIRELESS || "5000";
    $("cfg-min-safe").value = cfg.MIN_SAFE_MA || "1000";
    $("cfg-cc-ma").value = cfg.CC_MA || "6000";
    $("cfg-cc-bypass-wall").checked = cfg.CC_BYPASS_THERMAL_WALL === "1";

    $("cfg-bypass-auto").checked = cfg.BYPASS_AUTO_GAME === "1";
    $("cfg-game-grace").checked = cfg.GAME_BYPASS_GRACE === "1";
    const seconds = /^[+-]?\d+$/.test(cfg.GAME_BYPASS_GRACE_SEC) ? Number(cfg.GAME_BYPASS_GRACE_SEC) : 15;
    $("cfg-game-grace-sec").value = String(Math.max(1, Math.min(300, seconds)));
    $("cfg-bypass-temp-enable").checked = cfg.BYPASS_TEMP_ENABLE === "1";
    $("cfg-bypass-temp-on").value = cfg.BYPASS_TEMP_ON;
    $("cfg-bypass-temp-off").value = cfg.BYPASS_TEMP_OFF;
    $("cfg-game-policy").value = cfg.GAME_POLICY;
    $("cfg-game-max-ma").value = cfg.GAME_MAX_MA;
    $("cfg-bypass-guard").checked = cfg.BYPASS_LOW_SOC_GUARD === "1";
    $("cfg-bypass-min-soc").value = cfg.BYPASS_MIN_SOC || "20";
    $("cfg-bypass-ma").value = cfg.BYPASS_PSEUDO_MA || "1200";

    $("cfg-soc-enable").checked = cfg.SOC_LIMIT_ENABLE === "1";
    $("cfg-soc-max").value = cfg.SOC_MAX || "80";
    $("cfg-soc-min").value = cfg.SOC_MIN || "70";
    $("cfg-soc-prefer-bypass").checked = cfg.SOC_PREFER_BYPASS === "1";
    $("cfg-soc-hold").value = cfg.SOC_MIN_HOLD_SEC || "300";

    $("cfg-night-enable").checked = cfg.NIGHT_ENABLE === "1";
    $("cfg-night-start").value = cfg.NIGHT_START || "23:00";
    $("cfg-night-end").value = cfg.NIGHT_END || "07:00";
    $("cfg-night-ma").value = cfg.NIGHT_MAX_MA || "2000";

    Object.keys(exactScales).forEach(syncExact);
    syncLabels();
    globalBaseline = JSON.stringify(globalPatch());
    populateOverride(cfg);
  }
  function populateOverride(cfg) {
    $("override-state").textContent = cfg.HAL_OVERRIDE_ENABLE === "1" ? "覆写已启用" : "自动适配";
    $("cfg-hal-ov-en").checked = cfg.HAL_OVERRIDE_ENABLE === "1";
    $("cfg-hal-wired-node").value = cfg.HAL_WIRED_NODE || "";
    $("cfg-hal-wired-unit").value = cfg.HAL_WIRED_UNIT || "uA";
    $("cfg-hal-wls-node").value = cfg.HAL_WIRELESS_NODE || "";
    $("cfg-hal-wls-unit").value = cfg.HAL_WIRELESS_UNIT || "uA";
    $("cfg-hal-stop-node").value = cfg.HAL_STOP_NODE || "";
    $("cfg-hal-stop-on").value = cfg.HAL_STOP_ON_VAL || "0";
    $("cfg-hal-stop-off").value = cfg.HAL_STOP_OFF_VAL || "1";
    $("cfg-hal-stop-bypass").checked = cfg.HAL_STOP_IS_BYPASS === "1";

  }

  const UI_VERSION = "1.6.0-beta.1";
  const signals = {hold: "保持", tighten_rise: "持续升温，提前收紧", tighten_upper: "实温触发收紧", tighten_forecast: "预测触发收紧", relax_candidate: "可尝试回升"};
  const outcomes = {blocked:"初始状态或节点未确认，未写入", enable_ok: "开启命令成功", disable_ok: "关闭命令成功", enable_failed: "开启失败", disable_failed: "关闭失败", none: "尚未调用"};
  const currentResults = {retained:"保护期间保留较低上限", step_readback:"原厂档位已回读", step_pending:"等待档位回读", no_svooc:"未下发 SuperVOOC 档位", deferred: "等待旁路关闭，保留较低上限", idle: "未下发", observe: "仅观察", unsupported: "无可写节点", failed: "写入失败", ok: "已处理（旧版未分层）", unconfirmed: "命令已发送，回读未确认"};
  const ma = n => Number.isFinite(n) && n > 0 ? n + " mA" : "—";
  const signed = n => (n > 0 ? "+" : "") + n;
  const cpuTemp = n => Number.isFinite(n) && n >= 5 && n <= 130 ? n : null;
  const temp = n => Number.isFinite(n) ? n.toFixed(1) + " °C" : "—";
  let appStats = {state: "waiting"};

  function grid(id, pairs) {
    const box = $(id);
    box.textContent = "";
    for (const [key, value] of pairs) {
      const item = document.createElement("div");
      item.className = "kv-item";
      const name = document.createElement("span"), reading = document.createElement("span");
      name.className = "kv-k"; name.textContent = key;
      reading.className = "kv-v"; reading.textContent = value ?? "—";
      item.appendChild(name); item.appendChild(reading);
      box.appendChild(item);
    }
  }
  function versions(s) {
    const daemon = typeof s?.version === "string" ? s.version.replace(/^v/, "") : null;
    return {webui: UI_VERSION, daemon, match: daemon ? daemon === UI_VERSION : null};
  }
  function renderVersions(s) {
    const v = versions(s);
    grid("diag-versions", [["WebUI", v.webui], ["守护进程", v.daemon || "未上报"],
      ["版本核对", v.match == null ? "待确认" : v.match ? "一致" : "不一致"],
      ["状态时间", s?.ts ? new Date(s.ts * 1000).toLocaleString("zh-CN", {hour12:false}) : "—"]]);
    const warning = $("version-warning");
    warning.classList.toggle("hidden", v.match !== false);
    warning.textContent = v.match === false ? `WebUI ${v.webui} 与守护进程上报的 ${v.daemon} 不一致。请确认已重启设备，并重新打开模块页面。旧版缺失项显示为 —。` : "";
  }
  function renderApps(stats) {
    appStats = stats;
    const labelState = stats.state === "labels" ? "读取中" : stats.state === "labels_error" ? "读取失败" : stats.labels ?? "—";
    $("app-count").textContent = stats.installed == null ? "" : `已安装 ${stats.installed} · 名称 ${labelState} · 云控匹配 ${stats.matched ?? "—"}`;
    grid("diag-apps", [["已安装", stats.installed], ["已读取名称", labelState],
      ["系统名称", stats.systemLabels], ["APK 补齐", stats.apkLabels], ["当前云控分类", stats.categories],
      ["云控应用（去重）", stats.active], ["本机命中云控", stats.matched], ["仅历史分类", stats.history]]);
    $("diag-app-refresh").disabled = stats.state === "loading" || stats.state === "labels";
    $("diag-app-state").textContent = ({waiting:"等待名单读取", loading:"正在读取名单…", labels:"正在解析名称，可先按包名搜索。",
      error:"规则或名单读取失败，请重新读取。", packages_error:"安装名单不可用，请检查管理器授权。",
      labels_error:({reader:"名称读取器启动失败或超时", bridge:"名称传输不完整", packages:"名称名单读取失败", empty:"未读取到有效名称"})[stats.labelError] + "，仍可按包名搜索。", ready: stats.labels < stats.installed ? "部分名称缺失，可按包名搜索或重新读取。" : "已读取当前用户的名单。"})[stats.state];
  }
  // Attribute names suggest what to compare, not what the driver actually enforces.
  function limitRole(node) {
    const attr = String(node || "").split("/").pop();
    if (/^charge_control_limit(_max)?$/.test(attr)) return "可能为档位";
    if (attr === "input_current_limit") return "输入侧上限候选";
    if (attr === "current_max") return "电流上限候选";
    if (/^constant_charge_current(_max)?$/.test(attr)) return "恒流设置候选";
    return "接口含义待核实";
  }
  function limitPath(node, unit) {
    if (!node) return "未发现";
    const role = limitRole(node);
    const scale = role === "可能为档位" ? "不换算" :
      unit === "uA" || unit === "mA" ? "按 " + unit + " 解读" : "单位未知";
    return `${node}（${role} · ${scale}）`;
  }
  function showVerdict(text, warn = false) {
    const box = $("diag-verdict");
    if (box.textContent !== text) box.textContent = text;
    box.classList.toggle("warn", warn);
  }
  function chargingVerdict(s, historical, missing, scaled, comparable) {
    if (historical) return showVerdict("仅有历史读数，无法判断当前充电状态。", true);
    if (s.stop_unconfirmed || s.bypass_unconfirmed)
      return showVerdict("停充或旁路状态未确认，请先核对系统设置和下方开关记录。", true);
    if (s.limit_result === "unconfirmed" || s.limit_check === "unconfirmed")
      return showVerdict("限流写入后未确认，请核对系统充电设置，不要反复重试。", true);
    if (s.restore_pending || s.restore_yielded || s.oplus?.native?.result === "restore_pending")
      return showVerdict("原设置未确认恢复或控制已让出，请先核对系统充电设置。", true);
    if (missing) return showVerdict("采样中断，等待实时读数恢复。", true);
    if (s.source === "none") return showVerdict("未接电源，暂无充电限流请求。");
    if (s.effective_dry_run) return showVerdict("仅观察：显示的是计划上限，模块未执行限流。");
    if (s.oplus?.native?.armed) {
      if (s.limit_result === "failed") return showVerdict("原厂档位请求失败，请查看一加控制面板。", true);
      if (s.limit_result === "step_pending") return showVerdict("正在等待原厂档位回读，尚未确认。", true);
      return showVerdict("一加原生策略：原厂档位不等于电池实测电流。");
    }
    if (s.limit_result === "failed" || s.limit_command === "failed" || s.limit_command === "blocked")
      return showVerdict("本轮限流未完成，请核对接口权限和系统设置。", true);
    if (s.limit_result === "retained" || s.limit_result === "deferred")
      return showVerdict("保留了更低的电流上限，本轮未提高限流值。");
    if (s.limit_result === "unsupported") return showVerdict("当前通道没有可用的限流接口。");
    if (s.effective_dry_run !== false || !scaled || s.limit_result !== "ok" || s.limit_check !== "match")
      return showVerdict("缺少可核对的限流信息，暂不能判断效果。");
    if (comparable && s.limit_effect === "divergent" && s.limit_mismatch_samples >= 3)
      return showVerdict("节点回读一致，但电池电流连续偏高。请核对下方读数和单位。", true);
    return showVerdict("限流节点已核对，尚不能确认实际充电效果。");
  }
  function renderCharging(s, historical, missing, currentAvailable, watts) {
    const h = s.hal || {}, wired = s.source === "wired", wireless = s.source === "wireless";
    const active = !missing && (wired || wireless);
    const node = wired ? h.wired_node : h.wireless_node;
    const raw = wired ? s.wired_readback : s.wireless_readback;
    const unit = wired ? h.wired_unit : h.wireless_unit;
    const role = limitRole(node);
    const rawValid = active && node && Number.isSafeInteger(raw) && raw >= 0;
    const scaled = rawValid && role !== "可能为档位" && (unit === "uA" || unit === "mA");
    const readback = scaled ? (unit === "uA" ? raw / 1000 : raw) + " mA" :
      rawValid ? `原值 ${raw} · 不换算` : "—";
    const cfg = configReady ? state.config : {};
    const userWired = s.global_wired_ma ?? Number(cfg.MAX_MA_WIRED);
    const userWireless = s.global_wireless_ma ?? Number(cfg.MAX_MA_WIRELESS);
    const channel = wired ? "有线" : "无线";
    const user = wired ? userWired : userWireless;
    const cap = wired ? s.hal_wired_max_ma : s.hal_wireless_max_ma;
    const configured = active ? [[channel + "全局设置", ma(user)], [channel + "适配上限", ma(cap)],
      ["应用继承后上限", ma(s.policy_max_ma)], ["本次临时上限", ma(s.session_active && s.session_amp_ma)]] :
      [["有线全局设置", ma(userWired)], ["有线适配上限", ma(s.hal_wired_max_ma)],
       ["无线全局设置", ma(userWireless)], ["无线适配上限", ma(s.hal_wireless_max_ma)]];
    if (active && wired && s.screen === "interactive") configured.push(["亮屏全局", ma(s.global_screen_ma ?? Number(cfg.MAX_MA_SCREEN_ON))], ["亮屏继承后", ma(s.policy_screen_ma)]);
    if (active && !historical && Number.isInteger(s.night_local_min)) {
      const clock = m => String(Math.floor(m / 60)).padStart(2, "0") + ":" + String(m % 60).padStart(2, "0");
      const status = s.night_start === s.night_end ? "起止相同，时段为空" :
        s.night_local_min < 0 ? "时区未取得，等待重试" : !s.night_in_window ? "时段外" :
        s.night_exception ? "应用已设例外" : s.oplus?.native?.armed ? (s.oplus.native.held & 2 ? "原厂慢充请求中" : "未下发慢充") : s.effective_dry_run ? "时段内 · 仅观察" :
        s.state === "night_cap" ? "夜间封顶已参与决策" : s.target_ma > 0 && s.target_ma <= s.night_max_ma ?
          "时段内 · 请求未超上限" : "时段内 · 请核对当前策略";
      configured.push(["守护进程时间", s.night_local_min < 0 ? "—" : clock(s.night_local_min)],
        ["夜间时段", clock(s.night_start) + "–" + clock(s.night_end)],
        ["夜间上限", ma(s.night_max_ma)], ["夜间判定", status]);
    }
    if (!missing && !historical && s.oplus?.raw_valid)
      configured.push(["电池电流原值", String(s.raw_current)], ["节点单位", "未标定 · 原值不换算功率"]);
    const live = !missing && !historical;
    if (!historical && typeof s.tide_phase === "string") {
      const phases = {off:"未开启", idle:"等待接入", warming:"仅观察 · 采样预热", observe:"仅观察 · 不控制电流",
        paused:"暂停观察", missing:"采样中断", control:"模拟限流", gap:"模拟失联保护", rebuild:"模拟恢复预热",
        yielded:"已让权", locked:"保护锁定"};
      const phase = s.tide_phase;
      // WIRED_PILOT_BEGIN
      if (s.tide_pilot_authorized === true) phases.pilot = "有线实控内测";
      // WIRED_PILOT_END
      const trial = ["control", "gap", "rebuild", "pilot"].includes(phase);
      const confirmed = s.effective_dry_run === false && Number.isSafeInteger(s.tide_cap_ma) &&
        s.tide_cap_ma > 0 && s.tide_cap_ma <= 25000 && (phase === "gap" ||
          (active && s.limit_check === "match" && s.target_ma === s.tide_cap_ma));
      const label = Object.prototype.hasOwnProperty.call(phases, phase) ? phases[phase] : "状态未知";
      configured.push(["潮汐温控", !trial ? label : confirmed ? `${label} · ${ma(s.tide_cap_ma)}` : "未确认"]);
    }
    const layered = live && active && !s.oplus && typeof s.limit_writable === "boolean";
    if (live && active && !s.oplus) {
      if (node) configured.push(["节点含义", role], ["节点原值", rawValid ?
        `${raw} · ${scaled ? "按 " + unit + " 解读" : "不换算"}` : "—"]);
      if (currentAvailable && Number.isSafeInteger(s.raw_current))
        configured.push(["电池电流原值", `${s.raw_current} · 通用接口按 uA 解读，方向由守护进程判断`]);
    }
    const checks = {match:"一致", unavailable:"接口无可靠回读", unconfirmed:"未确认", none:"未核对"};
    const commands = {retained:"现值更低，未抬升", sent:"写入返回成功", unchanged:"读值已一致，未重写", blocked:"前置检查未通过", failed:"写入失败", none:"本轮未下发"};
    const comparable = currentAvailable && scaled && s.target_ma > 0 && readback === s.target_ma + " mA";
    chargingVerdict(s, historical, missing, scaled, comparable);
    const effects = {unknown:"证据不足", sample_only:"仅有电池侧采样", above:"采样偏高，继续观察", divergent:"连续偏高，请复核"};
    const evidence = layered ? [
      ["接口权限", s.limit_writable ? "检测为可写" : "未检测到可写接口"],
      ["本轮限流命令", commands[s.limit_command] || "未知"],
      ["限流节点核对", checks[s.limit_check] || "未知"],
      ["实际限流效果", (comparable && s.effective_dry_run === false && effects[s.limit_effect] || "证据不足") + " · 未验证"]
    ] : [];
    grid("diag-values", [...configured,
      [s.oplus?.native?.armed ? "策略电流目标" : s.effective_dry_run ? "计划上限" : "模块请求上限", s.oplus?.native?.armed ? ma(s.oplus.native.policy_ma) : active ? ma(s.target_ma) : "—"],
      [historical ? "上次节点回读" : layered ? "决策前节点回读" : "节点回读", s.oplus?.native?.armed && s.oplus.slow_enable === 1 ? s.oplus.slow_watt + " W 档" : readback],
      ...(layered && s.limit_result === "ok" ? [] : [["限流处理", live ? currentResults[s.limit_result] : "—"]]),
      ...evidence,
      [missing ? "电池采样不可用" : historical ? "上次电池采样" : "电池实测", currentAvailable ? s.current_ma + " mA · " + watts + " W" : "—"]]);
    $("diag-limit-note").textContent = missing ? "采样中断，等待恢复。" : !active ? "未接电源，暂不请求电流。" :
      cap > 0 && user > cap ? `全局设置高于${channel}适配上限 ${ma(cap)}。适配上限不是实测硬件极限。` : "适配上限来自当前后端，不是实测硬件极限。";
    if (live && active && node && !s.oplus && !scaled && rawValid)
      $("diag-limit-note").textContent += " 此节点可能使用档位或单位未知，不能将原值当作毫安值。";
    if (live && comparable && s.effective_dry_run === false && !s.oplus &&
        s.limit_result === "ok" && s.limit_mismatch_samples >= 3) {
      $("diag-limit-note").textContent += ` 连续三次采样电池实测高于请求，节点回读一致不代表限流生效。当前${channel}回读 ${readback}，电池侧 ${s.current_ma} mA。输入侧与电池侧不能直接比较，请核对节点单位和充电协议。`;
      if ([s.device,s.model].some(v => /^NX729J$/i.test(v)))
        $("diag-limit-note").textContent += " NX729J 的电流倍率尚未验证，不要按两者比值修改倍率。可在仅观察模式下对照未插电和充电样本。";
    }
    const bypass = h.true_bypass ? "真旁路节点" : h.pseudo_bypass ? "模拟旁路（厂商接口）" :
      s.oplus?.native?.armed & 8 ? "原厂 PLC 请求（实验）" : s.oplus?.matched ? "原生由系统管理 · 模块不接管" : "无旁路接口";
    const bool = value => value == null || !live ? "—" : value ? "是" : "否";
    const executing = !live ? "—" : s.effective_dry_run ? "仅观察" : s.applied_bypass == null ? "—" : s.applied_bypass ? bypass :
      s.oplus?.native?.armed ? "未确认 PLC 启用" : s.want_bypass && !h.true_bypass && !h.pseudo_bypass ? "仅请求低流" : "未开启";
    grid("diag-bypass", [["识别能力", bypass], ["策略请求旁路", bool(s.want_bypass)], ["守护记录", executing],
      ["游戏旁路保持", active && s.game_grace_sec > 0 && s.applied_bypass && !historical
        ? `剩余 ${s.game_grace_sec} 秒` + (s.game_grace_duration_s ? ` / 共 ${s.game_grace_duration_s} 秒` : "") : "—"],
      ["最近旁路命令", live ? outcomes[s.bypass_result] : "—"], ["请求停充", bool(s.want_charge_stop)],
      ...(live && s.stop_check ? [["旁路回读核对", checks[s.bypass_check]], ["最近停充命令", outcomes[s.stop_result]],
        ["停充回读核对", checks[s.stop_check]]] : [["停充命令记录", bool(s.applied_stop)]])]);
    if (s.archive_error) $("diag-limit-note").textContent += " 采样归档异常，请检查剩余空间；历史可能存在缺口。";
    const trend = active && Number.isFinite(s.slope_c_min) ? signed(s.slope_c_min.toFixed(2)) + " °C/分" : "—";
    const step = active && s.thermal_limit_ma > 0 && Number.isFinite(s.thermal_step_ma) ? signed(s.thermal_step_ma) + " mA" : "—";
    const cpu = live ? cpuTemp(s.cpu_temp_c) : null;
    const zone = cpu != null && Number.isInteger(s.cpu_zone) && s.cpu_zone >= 0 && s.cpu_zones_valid > 0
      ? `thermal_zone${s.cpu_zone} · ${s.cpu_zones_valid} 个有效` : "—";
    grid("diag-thermal", [["电池温度", missing ? "—" : temp(s.temp_c)], ["电池温度趋势", trend],
      ["处理器温度", temp(cpu)], ["CPU 温区", zone],
      [s.pred_horizon_s ? s.pred_horizon_s + " 秒预测" : "预测温度", active ? temp(s.pred_temp_c) : "—"],
      ["温控判定温度", active ? temp(s.control_temp_c) : "—"],
      ["温控信号", active ? signals[s.pred_signal] : "—"], ["当前温墙", active ? temp(s.active_wall_c) : "—"], ["硬保护", temp(s.hard_cutoff_c)],
      ["温控输入上限", active ? ma(s.thermal_ceiling_ma) : "—"], ["温控器输出", active ? ma(s.thermal_limit_ma) : "—"], ["本轮步进", step]]);
    $("diag-match").textContent = missing ? "等待采样恢复" : !active ? "未接电时不识别前台应用。" :
      "前台：" + (s.fg_pkg || "未获取") + " · 匹配：" + $("ap-active").textContent;
  }

  function policyEvents(lines) {
    const events = [];
    for (const line of lines) {
      const match = line.match(/^(\S+) \[(POLICY|INFO)\] (state=.+)$/);
      if (!match || !Number.isFinite(Date.parse(match[1]))) continue;
      const fields = Object.create(null);
      for (const field of match[3].split(" ")) {
        const [key, value] = field.split("=");
        if (value) fields[key] = value;
      }
      const num = key => Number.isFinite(parseFloat(fields[key])) ? parseFloat(fields[key]) : null;
      const active = ["wired", "wireless"].includes(fields.src);
      events.push({at: match[1], state: fields.state, source: fields.src, reason: fields.reason?.split(":")[0],
        mode: fields.mode, dry_run: fields.dry === "1", target_ma: active ? num("target") : null,
        temp_c: fields.src === "unknown" ? null : num("temp"), pred_temp_c: active ? num("pred") : null,
        control_temp_c: active ? num("control") : null, pred_horizon_s: active ? num("horizon") : null,
        slope_c_min: active ? num("slope") : null, wall_c: active && num("wall") != null ? num("wall") / 10 : null,
        signal: fields.signal, step_ma: active ? num("step") : null, category: fields.category, profile_changed: fields.changed === "1",
        session: fields.session, bypass_result: fields.bp, limit_result: fields.limit,
        game_grace: fields.grace === "1",
        want_bypass: fields.bypass == null ? null : fields.bypass === "1",
        want_charge_stop: fields.stop == null ? null : fields.stop === "1",
        retained: fields.retained == null ? null : fields.retained === "1", thermal_ceiling_ma: num("ceiling")});
    }
    return events.slice(-30);
  }
  function showEvents(lines) {
    const events = policyEvents(lines);
    const list = $("diag-events");
    list.textContent = events.length ? "" : "暂无策略记录";
    for (const e of events.reverse()) {
      const li = document.createElement("li"), time = document.createElement("time");
      const parts = [e.dry_run ? "仅观察" : "", stateLabelMap(e.state)[0], e.target_ma > 0 ? ma(e.target_ma) : "",
        temp(e.temp_c), signals[e.signal], e.step_ma ? "温控步进 " + signed(e.step_ma) + " mA" : "",
        e.game_grace ? "切出游戏 · 延迟退出旁路" : "",
        e.profile_changed ? "应用规则切换" : "", e.category !== "-" && e.category,
        e.session && e.session !== "-1,-1,-1,-1" ? "本次临时调整" : "", e.limit_result === "failed" ? "限流写入失败" : "",
        e.bypass_result?.endsWith("failed") ? outcomes[e.bypass_result] : "", e.reason];
      li.textContent = parts.filter(Boolean).join(" · ");
      time.textContent = new Date(e.at).toLocaleString("zh-CN", {hour12:false});
      li.appendChild(time); list.appendChild(li);
    }
  }

  // Keep each bridge command below shell/Binder argument limits. Only publish a complete snapshot.
  async function saveSnapshot(path, json) {
    const data = toBase64(json);
    if (data.length <= 48000) return writeFileAtomic(path, json);
    const tmp = path + ".partial";
    for (let pos = 0; pos < data.length; pos += 48000) {
      const result = await execCmd(`printf '%s' '${data.slice(pos, pos + 48000)}' | base64 -d ${pos ? ">>" : ">"} '${tmp}'`);
      if (result.errno) { await execCmd(`rm -f '${tmp}'`); return result; }
    }
    const result = await execCmd(`mv -f '${tmp}' '${path}'`);
    if (result.errno) await execCmd(`rm -f '${tmp}'`);
    return result;
  }
  function warsawDevice(s) {
    return s?.device === "warsaw" && s.model === "M332BF";
  }

  async function warsawCheck(status) {
    if (!warsawDevice(status)) return null;
    const reply = await execCmd(`sh '${MODDIR}/device-catalog.sh' warsaw-check`, 5000);
    if (reply.errno) return null;
    const fields = (reply.stdout || "").trim().split(/\r?\n/);
    const [firmware, usb, qi, wired, wireless, endUsb, endQi, end] = fields;
    if (fields.length !== 8 || end !== "." || firmware.length > 64 ||
        !/^OS\d+(?:\.[A-Z0-9]+)+$/.test(firmware) ||
        ![usb, qi, endUsb, endQi].every(v => /^[01?]$/.test(v)) ||
        ![wired, wireless].every(v => /^(?:\?|\d{1,10})$/.test(v))) return null;
    const source = usb !== endUsb || qi !== endQi ? "changed" :
      ({"10":"wired", "01":"wireless", "00":"offline", "11":"dual"})[usb + qi] || "unknown";
    const raw = source === "wired" ? wired : source === "wireless" ? wireless : null;
    return {firmware, source, online_before:[usb,qi], online_after:[endUsb,endQi],
      wired_raw:wired === "?" ? null : Number(wired), wireless_raw:wireless === "?" ? null : Number(wireless),
      active_readback:raw === null || raw === "?" ? "unknown" : Number(raw) === 0 ? "zero" : "positive"};
  }

  async function exportDiagnostics() {
    const button = $("btn-export-diag"), note = $("diag-export-state");
    if (button.disabled) return;
    button.disabled = true;
    note.textContent = "正在读取采样与策略记录…";
    const include = $("diag-include-app").checked;
    const checkWarsaw = $("diag-warsaw").checked && !$("diag-warsaw-row").hidden;
    $("diag-warsaw").checked = false;
    try {
      if (profiles && await profiles.ensureLoaded() && appStats.state === "labels") {
        note.textContent = "正在等待名称统计，最长 5 秒…";
        await Promise.race([profiles.waitForLabels(), new Promise(resolve => setTimeout(resolve, 5000))]);
      }
      await pollTelemetry();
      const [log, history] = await Promise.all([execCmd("tail -n 100 '" + LOG_PATH + "' 2>/dev/null"), execCmd("tail -n 121 '" + HISTORY_PATH + "' 2>/dev/null")]);
      const lines = log.errno ? [] : log.stdout.split(/\r?\n/).filter(Boolean);
      const status = state.status ? {...state.status} : null;
      if (status) { delete status.op_comparison; delete status.oplus; }
      if (status && !include) {
        delete status.fg_pkg; delete status.profile_pkg;
        if (status.reason) status.reason = status.reason.split(":")[0];
      }
      const rows = parseHistoryCsv(history.errno ? "" : history.stdout).map(r => ({ts: r.ts, temp_c: r.temp, cpu_temp_c: r.cpu, pred_c: r.pred,
        wall_c: r.wall, current_ma: r.curr, target_ma: r.target > 0 ? r.target : null, soc: r.soc, state: r.state, source: r.source,
        power_mw: r.power == null ? null : Math.round(r.power * 1000)}));
      const snapshot = {schema: 2, exported_at: new Date().toISOString(), versions: versions(status), status,
        config: configReady ? Object.fromEntries(Object.keys(parseConfigText("")).map(k => [k, state.config[k]])) : null, apps: appStats, includes_current_app: include,
        history: rows, policy_events: policyEvents(lines),
        log_tail: lines.slice(-60).map(line => line.replace(/(reason=\S+?):\S+/g, "$1")),
        unavailable: [!status && "status", !configReady && "config", history.errno && "history", log.errno && "log"].filter(Boolean)};
      if (checkWarsaw) {
        const check = await warsawCheck(status).catch(() => null);
        if (check) snapshot.warsaw_check = check;
        else snapshot.unavailable.push("warsaw_check");
      }
      const base = "/sdcard/Download/charge_pilot_diag_" + Date.now();
      const path = base + ".json", archive = base + ".csv.zst";
      const partial = archive + ".partial";
      note.textContent = "正在导出全部历史采样…";
      // Stream on-device, never carry the complete history through Binder.
      const full = await execCmd(`if [ -d '${MODDIR}/runtime/samples' ]; then ` +
        `if '${MODDIR}/bin/charged' --help 2>&1 | grep -q -- '--export-history' && ` +
        `'${MODDIR}/bin/charged' --moddir '${MODDIR}' --export-history > '${partial}' && ` +
        `mv -f '${partial}' '${archive}'; then echo saved; else rm -f '${partial}'; exit 1; fi; fi`);
      if (full.errno) throw Error("完整采样写入失败，请检查存储空间和权限");
      const saved = full.stdout?.trim() === "saved";
      snapshot.history_archive = saved ? archive.split("/").pop() : null;
      if (!saved) snapshot.unavailable.push("history_archive");
      const result = await saveSnapshot(path, JSON.stringify(snapshot));
      if (result.errno) {
        if (saved) await execCmd(`rm -f '${archive}'`);
        throw Error(result.stderr || "写入失败");
      }
      note.textContent = saved ? `已导出 ${path} 和同名 .csv.zst 全部已保存采样。` : `仅导出 ${path}，尚无历史归档。`;
      if (checkWarsaw) {
        const result = snapshot.warsaw_check?.active_readback;
        note.textContent += result === "positive" ? " 已附 MCA 读数，不代表限流生效。" :
          result === "zero" ? " 当前通道读数为零，不能作为恢复基线。" : " 未取得明确的供电通道或读数。";
      }
      if (status?.archive_error) note.textContent += " 归档异常，采样可能不完整。";
      $("diag-include-app").checked = false;
    } catch (error) { note.textContent = "导出失败：" + error.message; }
    finally { button.disabled = false; showToast(note.textContent); }
  }

  function stateLabelMap(st) {
    var map = {
      unplugged: ["未插电", ""],
      hard_cutoff: ["硬红线保护", "danger"],
      manual_stop: ["已手动停充", "warn"],
      soc_limit_bypass: ["上限维持策略", "ok"],
      soc_limit_stop: ["上限停充保持", "warn"],
      bypass_active: ["旁路策略中", "ok"],
      temp_bypass: ["温控旁路中", "ok"],
      sensor_missing: ["采样中断", "warn"],
      stop_retry: ["停充未生效，等待重试", "danger"],
      resume_retry: ["恢复充电未生效，等待重试", "warn"],
      bypass_retry: ["旁路未生效，等待重试", "warn"],
      game_cap: ["游戏限流中", "ok"],
      bypass_deferred_low_soc: ["低电保底缓充", "warn"],
      night_cap: ["夜间慢充封顶", "ok"],
      thermal: ["动态温控中", "ok"],
      cc: ["恒流直充中", "ok"],
      cc_thermal_clamp: ["恒流温墙兜底", "warn"],
      stopped: ["守护已停止", "danger"]
    };
    return map[st] || [st || "未知", ""];
  }

  var pendingCharge = null;

  function updateChargeButton() {
    var s = state.status;
    var age = s ? Date.now() / 1000 - Number(s.ts) : NaN;
    var live = s && s.running && age >= 0 && age <= 60;
    var action = live && s.sample_valid !== false && s.state !== "sensor_missing" && !s.effective_dry_run && (s.source === "wired" || s.source === "wireless") && s.manual_charge_action;
    if (pendingCharge && (action !== pendingCharge.action || Date.now() > pendingCharge.until)) pendingCharge = null;
    var btn = $("btn-manual-charge");
    btn.disabled = !!pendingCharge || (action !== "start" && action !== "stop");
    btn.textContent = pendingCharge ? "等待执行…" : action === "start" ? "开始充电" : action === "stop" ? "停止充电" : "暂不可用";
    $("manual-charge-hint").textContent = !live ? "等待守护进程状态" : s.source === "none" ? "请先连接充电器" : s.effective_dry_run ? "试运行模式不控制硬件" : btn.disabled && !pendingCharge ? "当前保护状态或设备不支持手动切换" : "手动切换不会修改电量上下限";
    $("manual-charge-hint").hidden = !live || !!pendingCharge || action === "start" || action === "stop" || s.effective_dry_run || s.state === "sensor_missing";
    return action;
  }

  // WIRED_PILOT_BEGIN
  function pilotReady(s) {
    const age = Math.floor(Date.now()/1000) - s?.ts;
    return s?.tide_pilot_ready === true && s.version === UI_VERSION && s.running === true && s.tide_pilot_authorized === false &&
      Number.isSafeInteger(s.pid) && s.pid > 0 && Number.isSafeInteger(s.ts) && age >= 0 && age <= 5 &&
      s.source === "wired" && s.state === "thermal" && s.sample_valid === true && s.current_valid === true &&
      s.effective_dry_run === false && s.limit_check === "match" && s.target_ma > 1000 &&
      s.wired_readback === s.target_ma * ({uA:1000,mA:1}[s.hal?.wired_unit] || NaN);
  }

  function renderPilot(s, historical) {
    const active = s.tide_pilot_authorized === true;
    const ready = pilotReady(s);
    $("pilot-panel").hidden = typeof s.tide_pilot_authorized !== "boolean";
    if (!ready) $("pilot-ok").checked = false;
    $("pilot-start").disabled = !ready || !$("pilot-ok").checked;
    $("pilot-consent").hidden = $("pilot-start").hidden = active;
    $("pilot-stop").hidden = !active;
    const confirmed = !historical && s.tide_phase === "pilot" && s.limit_check === "match" &&
      s.tide_cap_ma === s.target_ma && s.target_ma > 0 && s.target_ma <= 25000;
    $("pilot-note").textContent = active ? (confirmed ? `已授权 · 已回读 ${s.tide_cap_ma} mA` :
      "已授权 · 当前未确认接管，等待有效有线通道") : ready ? "可开启 · 授权在重启后保留，可随时撤销" :
      "未运行 · 需要明确有线供电、动态温控及已确认的线性限流通道";
  }

  // WIRED_PILOT_END
  function renderStatus(s) {
    if (!s) return;
    const app = s.profile_pkg ? (profiles?.displayName(s.profile_pkg) || s.profile_pkg) : "全局默认";
    const category = ({game:"游戏", image:"图像", read:"阅读"})[s.profile_category] || s.profile_category;
    $("ap-active").textContent = app + (category ? " · " + category : "") + (s.profile_retained ? " · 锁屏保留" : "");
    $("hdr-device").textContent = [s.device, s.version && "v" + s.version].filter(Boolean).join(" · ");

    var pill = $("hdr-state-pill");
    var stInfo = stateLabelMap(s.state);
    if (s.state === "bypass_retry" && s.reason === "bypass_disable_failed_retry")
      stInfo = ["旁路关闭失败，等待重试", "warn"];
    if (s.state === "bypass_active") {
      if (s.effective_dry_run) stInfo = ["计划旁路", ""];
      else if (s.bypass_result === "enable_failed") stInfo = ["旁路命令失败", "warn"];
      else if (s.game_grace_sec > 0 && s.applied_bypass) stInfo = [
        (s.hal?.true_bypass ? "游戏旁路保持" : "游戏模拟旁路保持") + " · " + s.game_grace_sec + " 秒", "ok"];
      else if (s.applied_bypass) stInfo = [s.hal?.true_bypass ? (s.bypass_check === "match" ? "旁路节点回读一致" : "旁路已请求") : "模拟旁路已请求", "ok"];
      else if (s.hal && !s.hal.true_bypass && !s.hal.pseudo_bypass) stInfo = ["无旁路接口 · 低流策略", "warn"];
    }
    if (s.oplus?.native?.armed && s.want_bypass) stInfo = [s.applied_bypass ? "原厂 PLC 状态已回读" : "PLC 请求未确认", "warn"];
    var nowSec = Math.floor(Date.now() / 1000);
    var ageSec = (s.ts && Number(s.ts) > 1000000000) ? (nowSec - Number(s.ts)) : 0;
    var stale = Boolean(s.running && (!Number.isFinite(s.ts) || s.ts <= 1000000000 || ageSec > 60 || ageSec < 0));
    var historical = stale || !s.running;
    // WIRED_PILOT_BEGIN
    renderPilot(s, historical);
    // WIRED_PILOT_END
    var sampleMissing = s.state === "sensor_missing" || s.sample_valid === false;
    if (stale) {
      var mins = Math.max(1, Math.floor(ageSec / 60));
      pill.textContent = "心跳超时 (" + mins + "分钟前)";
      pill.className = "status-pill danger";
    } else if (!s.running) {
      pill.textContent = "守护未运行";
      pill.className = "status-pill danger";
    } else {
      pill.textContent = s.oplus?.native?.armed ? "原生策略" : s.effective_dry_run ? "仅观察" : stInfo[0];
      pill.className = "status-pill " + (s.effective_dry_run ? "warn" : stInfo[1]);
    }

    var banner = $("dry-run-banner");
    if (stale) {
      banner.classList.remove("hidden");
      $("dry-run-banner-text").textContent =
        "守护进程状态已超过 " + ageSec + " 秒未更新，可能异常退出或挂起；请前往诊断页查看日志或重启模块。";
    } else if (s.boot_unavailable) {
      banner.classList.remove("hidden");
      $("dry-run-banner-text").textContent = "无法核对本次启动标识，已暂停通用充电控制。" +
        (s.restore_pending ? "原设置尚未确认恢复，请核对系统充电设置。" : "") + "标识可读后请重新探测。";
    } else if (s.stop_unconfirmed || s.bypass_unconfirmed) {
      banner.classList.remove("hidden");
      const control = s.stop_unconfirmed ? (s.bypass_unconfirmed ? "停充和旁路" : "停充") : "旁路";
      $("dry-run-banner-text").textContent = control + "状态未确认，策略已暂停。请核对系统充电设置后重新探测。无法回读时请重启手机。";
    } else if (s.limit_result === "unconfirmed") {
      banner.classList.remove("hidden");
      $("dry-run-banner-text").textContent = "限流写入后回读未确认，策略已暂停。请核对系统设置与节点，确认安全后在非仅观察模式重新探测。";
    } else if (s.restore_pending || s.restore_yielded) {
      banner.classList.remove("hidden");
      $("dry-run-banner-text").textContent = s.restore_pending ?
        (s.running ? "原设置尚未确认恢复，已暂停策略。仅观察期间不自动重试。请先核对系统充电设置。" :
          "守护已停止，原设置尚未确认恢复。请核对系统充电设置。") :
        "限流节点或读数已变化，未覆盖当前值。请核对系统充电设置。如需恢复策略，请关闭仅观察后手动重新探测。";
    } else if (s.oplus?.native?.armed || s.oplus?.native?.held) {
      banner.classList.remove("hidden");
      $("dry-run-banner-text").textContent = s.oplus.native.result === 'restore_pending' ?
        (sampleMissing || !s.running ? '原厂设置尚未确认恢复，请核对系统充电设置。' : '原厂设置尚未确认恢复，请查看一加控制面板。') :
        '一加原生策略 · 按全局、应用和临时设置运行。原厂档位不等于实测电流。';
    } else if (s.effective_dry_run) {
      banner.classList.remove("hidden");
      $("dry-run-banner-text").textContent = s.hal?.backend === "oplus:pjx110:monitor"
        ? "一加 PJX110 · 仅观察，当前未下发策略。自动策略状态见下方。"
        : s.hal?.backend === "oplus:pjx110:unmatched" ? "机型或系统与 PJX110 适配范围不符。仅观察，不沿用其他固件的电流换算。"
        : s.unverified_device
        ? "本机仅探测到候选接口，未匹配本地配置。已强制仅观察，不执行限流、停充或旁路。请查看诊断 → 设备适配中心。"
        : s.auto_dry_run
        ? "未探测到可写充电控制节点，已自动降级为 Dry-Run 观测模式（可在诊断页配置手动覆写）。"
        : "当前已启用 Dry-Run 试运行模式：所有决策仅记录展示，不写入硬件节点。";
    } else {
      banner.classList.add("hidden");
    }

    $("m-temp").textContent = !sampleMissing && Number.isFinite(s.temp_c) ? s.temp_c.toFixed(1) + " °C" : "—";
    $("m-cpu").textContent = sampleMissing || historical ? "—" : temp(cpuTemp(s.cpu_temp_c));
    $("m-pred").textContent =
      sampleMissing || s.source === "none" || !Number.isFinite(s.pred_temp_c) ? "—" : "预测: " + temp(s.pred_temp_c) + (Number.isFinite(s.slope_c_min) ? " (" + s.slope_c_min.toFixed(2) + "°C/分)" : "");
    var currentAvailable = !sampleMissing && s.current_valid !== false && Number.isFinite(s.current_ma);
    $("m-curr").textContent = currentAvailable ? s.current_ma + " mA" : "—";
    var v = s.voltage_mv ? (s.voltage_mv / 1000).toFixed(2) : "--";
    var w = currentAvailable && s.voltage_mv > 0 && Number.isFinite(s.power_mw) ? (s.power_mw / 1000).toFixed(1) : "--";
    $("m-voltage").textContent = sampleMissing || v === "--" ? "—" : v + " V";
    $("m-power").textContent = w === "--" ? "—" : w + " W";
    $("m-target").textContent = s.oplus?.native?.armed ? (s.oplus.native.policy_ma > 0 ? s.oplus.native.policy_ma + " mA" : "—") : !sampleMissing && s.target_ma >= 0 ? s.target_ma + " mA" : "—";
    $("m-target-label").textContent = s.oplus?.native?.armed ? "策略目标" : historical ? "上次上限" : s.effective_dry_run ? "计划上限" : "请求上限";
    $("m-wall").textContent = sampleMissing || !s.active_wall_c ? "—" : temp(s.active_wall_c);
    const hasSoc = !sampleMissing && Number.isFinite(s.soc) && s.soc >= 0 && s.soc <= 100;
    $("m-soc").textContent = hasSoc ? s.soc : "—";
    $("m-soc").setAttribute("data-unit", hasSoc ? "%" : "");
    $("m-soc").setAttribute("aria-label", hasSoc ? "电量 " + s.soc + "%" : "电量未知");
    $("charge-mark").hidden = !hasSoc || historical || !currentAvailable || s.current_ma <= 0 || s.source === "none";
    const channel = ({wired:"有线", wireless:"无线", none:"未连接电源"})[s.source] || "电源未知";
    const scene = ({interactive:"亮屏", idle:"息屏"})[s.screen];
    const protocol = s.source !== "none" && !["Unknown", "None", "Wireless"].includes(s.protocol) && s.protocol?.replace(/_/g, " ");
    $("m-scene").textContent = sampleMissing ? "—" : historical ? "历史读数" : [channel, protocol, s.source === "wired" && s.oplus?.matched && s.oplus.fast === 1 && "快充标志", scene].filter(Boolean).join(" · ");
    const mode = s.mode === "cc" ? (s.oplus?.matched ? "固定电流目标" : "恒流模式") : s.mode === "thermal" ? "动态温控" : "";
    $("overview-state").textContent = sampleMissing ? "采样中断 · 暂无实时读数" : historical ? "状态未更新 · 历史读数" : s.effective_dry_run ? "仅观察 · 未控制充电" :
      [mode, category, s.profile_retained && "锁屏保留", s.session_active && "本次临时调整"].filter(Boolean).join(" · ") || stInfo[0];
    $("m-reason").textContent = app;
    $("current-rule").setAttribute("aria-label", "查看当前规则：" + app);
    $("overview-reason").textContent = !historical && !sampleMissing && s.source === "none" ? "未插电 · 低频采样，读数为最近一次记录" : s.game_grace_sec > 0 && s.applied_bypass && !historical && !sampleMissing
      ? "切回游戏可继续旁路，到时恢复当前策略" : !historical && !sampleMissing && s.limit_result === "failed" ? "限流写入失败，请查看诊断" : "";
    $("session-open").disabled = !sessionReady(s);
    $("session-status").textContent = "当前接口不支持临时调整";
    $("session-status").hidden = sessionReady(s) || s.source === "none" || historical || sampleMissing || s.effective_dry_run;
    renderCharging(s, historical, sampleMissing, currentAvailable, w);
    $("diag-reason").textContent = (historical ? "历史状态 · " : s.effective_dry_run ? "仅观察 · " : "") + stInfo[0] + " · " + (s.device || "设备未知");
    $("diag-code").textContent = "决策原因：" + (s.reason || "未上报");
    if (s.hal) {
      var bpBadge = $("badge-bypass-cap");
      if (s.oplus?.native?.armed) {
        bpBadge.textContent = "原厂接口";
        bpBadge.className = "badge warn";
        $("quick-bypass-hint").textContent = s.oplus.native.armed & 8 ? "PLC 按授权策略请求，是否执行由系统决定" : "PLC 不可用，游戏旁路优先时尝试游戏限流";
      } else if (s.unverified_device) {
        bpBadge.textContent = "仅观察";
        bpBadge.className = "badge warn";
        $("quick-bypass-hint").textContent = s.oplus?.matched ? "原生旁路请在游戏助手切换，模块不会代为操作" : "本机接口尚未确认，不会控制旁路";
      } else if (s.hal.true_bypass) {
        bpBadge.textContent = "真旁路节点";
        bpBadge.className = "badge ok";
        $("quick-bypass-hint").textContent = "识别到有线真旁路节点";
      } else if (s.hal.pseudo_bypass) {
        bpBadge.textContent = "厂商/伪旁路";
        bpBadge.className = "badge warn";
        $("quick-bypass-hint").textContent = "厂商旁路 + 低流保护（有线）";
      } else {
        bpBadge.textContent = "未探测到旁路";
        bpBadge.className = "badge";
        $("quick-bypass-hint").textContent = "硬件未暴露旁路接口（降级低流）";
      }
      renderDiagnostics(s);
    }
  }

  function renderDiagnostics(s) {
    var kv = $("diag-device-kv");
    var hal = s.hal || {};
    var items = [
      ["设备代号", s.device || "--"],
      ["设备型号", s.model || "--"],
      ["命中后端", hal.backend || "--"],
      ["使用 Profile", hal.profile || "自动探测"],
      ["守护进程 PID", s.running ? String(s.pid ?? "—") : "未运行"],
      ["能力掩码", "0x" + Number(hal.caps_mask || 0).toString(16)]
    ];
    kv.innerHTML = "";
    items.forEach(function (pair) {
      var div = document.createElement("div");
      div.className = "kv-item";
      div.innerHTML = '<div class="kv-k"></div><div class="kv-v"></div>';
      div.querySelector(".kv-k").textContent = pair[0];
      div.querySelector(".kv-v").textContent = pair[1];
      kv.appendChild(div);
    });

    var tbody = $("diag-cap-tbody");
    tbody.innerHTML = "";
    var caps = [
      ["有线限流接口", hal.wired_curr, limitPath(hal.wired_node, hal.wired_unit)],
      ["无线限流接口", hal.wireless_curr, limitPath(hal.wireless_node, hal.wireless_unit)],
      ["真旁路节点", hal.true_bypass, hal.bypass_node || "未发现"],
      ["厂商 / 伪旁路", hal.pseudo_bypass, hal.micharge_bypass ? "IMiCharge HAL + 限流" : "未发现"],
      ["独立停充开关", hal.charge_disable, hal.micharge_stop ? "IMiCharge HAL" : (hal.stop_node || "未发现")],
      ["输入挂起 (非旁路)", hal.input_suspend, hal.input_suspend ? (hal.stop_node || "仅用于停充回退") : "未使用"]
    ];
    if (s.oplus?.matched) caps.push(["SuperVOOC 档位", !!(s.oplus.native?.armed & 2), currentResults[s.limit_result] || "未请求"]);
    caps.forEach(function (row) {
      var tr = document.createElement("tr");
      var td1 = document.createElement("td");
      td1.textContent = row[0];
      var td2 = document.createElement("td");
      var sp = document.createElement("span");
      sp.className = "badge " + (row[1] ? (s.unverified_device ? "warn" : "ok") : "");
      sp.textContent = row[1] ? (s.unverified_device ? "候选" : "已识别") : "无";
      td2.appendChild(sp);
      var td3 = document.createElement("td");
      td3.textContent = row[2];
      td3.style.wordBreak = "break-all";
      tr.appendChild(td1);
      tr.appendChild(td2);
      tr.appendChild(td3);
      tbody.appendChild(tr);
    });
  }

  function renderChart(rows) {
    var svg = $("trend-svg");
    if (!svg) return;
    if (!rows || rows.length < 2) {
      svg.innerHTML = '<text x="180" y="88" text-anchor="middle" fill="#94a3b8" font-size="12">采样 2 点以上后显示曲线</text>';
      $("cpu-svg").innerHTML = '<text x="180" y="88" text-anchor="middle">等待处理器温度样本</text>';
      $("power-svg").innerHTML = '<text x="180" y="88" text-anchor="middle">等待功率样本</text>';
      $("chart-meta").textContent = "当前样本数: " + (rows ? rows.length : 0);
      return;
    }

    var now = rows[rows.length-1].ts;
    rows = rows.filter(function(r){return r.ts >= now-300 && r.ts <= now;});
    // The rolling cache holds only ~2 minutes of one-second samples.
    const age = now - Math.min(...rows.map(r=>r.ts));
    const span = age <= 30 ? 30 : age <= 60 ? 60 : age <= 120 ? 120 : 300;
    const start = now - span, tick = span === 30 ? 5 : span === 300 ? 60 : span/4;
    const duration = s => s%60 ? s+'秒' : s/60+'分';
    var x = function(t){return 38+(t-start)*282/span;};
    function draw(node,left,right,min,max,imax,series){
      var y=function(v){return 128-(v-min)*106/(max-min);};
      var markup='<text x="5" y="12">'+left+'</text><text x="355" y="12" text-anchor="end">'+right+'</text>';
      for(var i=0;i<=4;i++){
        var val=min+(max-min)*i/4, py=y(val);
        markup+='<path d="M38 '+py+'H320" stroke="var(--border)" stroke-dasharray="3 3"/><text x="33" y="'+(py+3)+'" text-anchor="end">'+Number(val.toFixed(1))+'</text>';
        if(imax) markup+='<text x="325" y="'+(py+3)+'">'+Number((i*imax/4).toFixed(1))+'</text>';
      }
      if(min<0&&max>0) markup+='<path d="M38 '+y(0)+'H320" stroke="var(--muted)" stroke-dasharray="3 3"/>';
      for(let s=span;s>=0;s-=tick) markup+='<text x="'+x(now-s)+'" y="151" text-anchor="middle">'+(s?'−'+duration(s):'最新')+'</text>';
      series.forEach(function([get,color,gap=60]){
        let path='', last=null;
        for (const r of rows) {
          const v=get(r);
          if (!Number.isFinite(v)) { last=null; continue; }
          const move=last===null || r.ts<=last || r.ts-last>gap;
          path+=(move?' M':' L')+x(r.ts).toFixed(1)+' '+y(v).toFixed(1);
          // A round zero-length stroke keeps isolated readings visible across gaps.
          if (move) path+='h0';
          last=r.ts;
        }
        markup+='<path d="'+path+'" fill="none" stroke="'+color+'" stroke-linecap="round" stroke-width="2"/>';
      });node.innerHTML=markup;
    }
    var lo=Math.min(30,...rows.map(r=>Math.min(r.temp,r.pred ?? r.temp))),hi=Math.max(42,...rows.map(r=>Math.max(r.temp,r.pred ?? r.temp,r.wall ?? r.temp))), imax=Math.max(2,...rows.map(r=>Math.abs(r.curr)/1000));
    draw(svg,'°C','A',lo,hi,imax,[[r=>r.temp,'var(--temp)'],[r=>r.pred,'var(--pred)'],[r=>r.curr === null ? null : lo+Math.abs(r.curr)/1000/imax*(hi-lo),'var(--curr)'],[r=>r.wall,'var(--wall)']]);
    const cpu=$("cpu-svg"), degrees=rows.map(r=>r.cpu).filter(Number.isFinite);
    if (degrees.length < 2) cpu.innerHTML='<text x="180" y="88" text-anchor="middle">暂无足够的 CPU 温度样本</text>';
    else draw(cpu,'°C','',Math.floor(Math.min(...degrees))-2,Math.ceil(Math.max(...degrees))+2,0,[[r=>r.cpu,'var(--cpu)',1]]);
    var power=$("power-svg"), watts=rows.map(r=>r.power).filter(Number.isFinite);
    if (watts.length < 2) power.innerHTML='<text x="180" y="88" text-anchor="middle">等待新版本功率样本</text>';
    else draw(power,'W','',Math.min(-5,...watts),Math.max(10,...watts),0,[[r=>r.power,'var(--power)']]);
    const windowLabel = span < 60 ? span + " 秒" : span/60 + " 分钟";
    $("chart-meta").textContent="最近 " + windowLabel + " · " + rows.length + " 个采样点 · 截至 " + new Date(now * 1000).toLocaleTimeString("zh-CN", {hour12:false});
  }

  var configQueue = Promise.resolve(), configReady = false, configLoading = null;
  var CONFIG_NOT_READY = "全局配置未成功读取，请先重新读取。";
  function syncConfigButtons() {
    $("btn-save-scenes").disabled = !configReady || globalSaving;
    $("btn-save-override").disabled = !configReady;
    $("btn-auto-nodes").disabled = !configReady;
  }
  function saveConfig(patch, okMsg) {
    var op = configQueue.then(async function () {
      if (!configReady) return {errno: 1, stderr: CONFIG_NOT_READY};
      var proposed = Object.assign({}, state.config, patch);
      if (patch.BYPASS_TEMP_ON !== undefined && proposed.BYPASS_TEMP_ENABLE === "1" &&
          !(Number(proposed.BYPASS_TEMP_OFF) < Number(proposed.BYPASS_TEMP_ON) && Number(proposed.BYPASS_TEMP_ON) < Number(proposed.HARD_CUTOFF_TEMP))) {
        $("group-bypass").open = true;
        $("exact-bypass-temp-on").focus();
        return {errno: 1, stderr: "旁路开启温度须高于退出温度，且低于硬高温红线"};
      }
      var res = await writeFileAtomic(CONF_PATH, serializeConfig(proposed));
      if (res.errno === 0) {
        state.config = proposed;
        if (profiles) profiles.updateConfig(state.config);
      }
      return res;
    }).catch(function (err) { return {errno: 1, stderr: String(err)}; });
    configQueue = op;
    return op.then(function (res) {
      showToast(res.errno === 0 ? okMsg : "保存配置失败：" + res.stderr);
      return res;
    });
  }

  function loadInitialConfig() {
    if (configLoading) return configLoading;
    configReady = false;
    syncConfigButtons();
    $("config-retry").disabled = true;
    configLoading = Promise.resolve().then(function () { return Promise.all([
      execCmd("cat '" + CONF_PATH + "' 2>/dev/null"),
      execCmd("cat '" + GAMES_PATH + "' 2>/dev/null")
    ]); }).then(function (results) {
      var conf = results[0];
      if (!conf || conf.errno !== 0 || !/^\s*[A-Z][A-Z0-9_]*[ \t]*=/m.test(conf.stdout || "")) return false;
      state.config = parseConfigText(conf.stdout);
      state.games = parseGamesText(results[1].stdout);
      populateConfigUI(state.config);
      if (profiles) profiles.updateConfig(state.config);
      configReady = true;
      return true;
    }).catch(function () { return false; }).finally(function () {
      configLoading = null;
      $("config-warning").classList.toggle("hidden", configReady);
      $("config-retry").disabled = false;
      syncConfigButtons();
    });
    return configLoading;
  }

  var currentTab = "tab-home", pollPending = null, lastChartText = null;
  function pollTelemetry() {
    if (document.hidden) return Promise.resolve();
    if (pollPending) return pollPending;
    var chartVisible = currentTab === "tab-home";
    pollPending = Promise.all([
      execCmd("cat '" + STATUS_PATH + "' 2>/dev/null", 15000),
      chartVisible ? execCmd("tail -n 121 '" + HISTORY_PATH + "' 2>/dev/null", 15000) : null
    ]).then(function (results) {
      if (results[0].stdout && results[0].stdout.trim().startsWith("{")) {
        try {
          state.status = JSON.parse(results[0].stdout);
          renderStatus(state.status);
        } catch (e) {
          state.status = null;
          $("session-open").disabled = true;
        }
      } else {
        var pill = $("hdr-state-pill");
        state.status = null;
        $("session-open").disabled = true;
        pill.textContent = "守护未运行";
        pill.className = "status-pill danger";
      }
      renderVersions(state.status);
      const locked = !!state.status?.auto_dry_run;
      const pjx = !!state.status?.oplus?.matched;
      $("mode-btn-cc").textContent = pjx ? "固定电流目标" : "直接恒流模式";
      $("cfg-cc-bypass-wall").disabled = pjx;
      if (pjx) $("cfg-cc-bypass-wall").checked = false;
      $("dry-policy-hint").textContent = pjx ? "原生策略在概览启用。仅观察会暂停执行；一加不跳过温墙，电流目标按 SuperVOOC 档位执行。" : locked ? "系统已强制仅观察。此开关仅保存偏好，关闭也不会解除硬件保护。" : "只记录决策，不写充电节点";
      if (compat) compat.update();
      if (opMonitor) opMonitor.update();
      $("override-details").hidden = !!state.status?.hal?.backend?.startsWith("oplus:pjx110:");
      if (!state.status) {
        $("hdr-state-pill").textContent = "暂无状态";
        $("hdr-state-pill").className = "status-pill warn";
        $("hdr-device").textContent = "v" + UI_VERSION;
        $("m-soc").setAttribute("data-unit", "");
        $("m-soc").setAttribute("aria-label", "电量未知");
        $("charge-mark").hidden = true;
        $("ap-active").textContent = "等待状态更新";
        $("badge-bypass-cap").className = "badge";
        $("badge-bypass-cap").textContent = "未确认";
        $("quick-bypass-hint").textContent = "等待硬件能力信息";
        $("dry-run-banner").classList.add("hidden");
        $("overview-state").textContent = "未收到守护进程状态";
        $("overview-reason").textContent = "";
        $("m-reason").textContent = "当前策略";
        $("current-rule").disabled = true;
        $("current-rule").setAttribute("aria-label", "等待当前规则");
        $("session-status").hidden = false;
        $("session-status").textContent = "请在模块管理器中打开，确认模块已启用";
        showVerdict("未收到守护进程状态，暂不能判断充电情况。", true);
        $("diag-reason").textContent = "暂无状态数据";
        ["diag-code","diag-values","diag-device-kv","diag-cap-tbody","diag-bypass","diag-thermal","diag-match","diag-limit-note"].forEach(function (id) { $(id).textContent = ""; });
        ["m-temp","m-cpu","m-pred","m-curr","m-power","m-voltage","m-target","m-wall","m-soc","m-scene"].forEach(function (id) { $(id).textContent = "—"; });
      } else $("current-rule").disabled = false;
      updateChargeButton();
      if (currentTab === "tab-diag" && Date.now() - lastLogRefresh > 10000) refreshLog();
      if (results[1] && currentTab === "tab-home" && !document.hidden) {
        var text = results[1].stdout || "";
        if (text !== lastChartText) {
          state.history = text ? parseHistoryCsv(text) : [];
          renderChart(state.history);
          lastChartText = text;
        }
      }
    }).finally(function () { pollPending = null; });
    return pollPending;
  }

  var lastLogRefresh = 0;
  function refreshLog() {
    lastLogRefresh = Date.now();
    return execCmd("tail -n 80 '" + LOG_PATH + "' 2>/dev/null").then(function (res) {
      $("diag-log-box").textContent = res.stdout || "暂无日志记录";
      showEvents((res.stdout || "").split(/\r?\n/));
    });
  }

  var profiles = null, sessionSending = false;
  var navigating = false;
  async function navigate(target) {
    if (navigating) return false;
    if (target === currentTab) return true;
    navigating = true;
    try {
      if (currentTab === "tab-scenes" && profiles && !(await profiles.leave())) return false;
      if (currentTab === "tab-thermal") {
        if (globalSaving) return false;
        if (configReady && (JSON.stringify(globalPatch()) !== globalBaseline || !exactIsValid())) {
          var choice = await confirmGlobalLeave();
          if (choice === "cancel" || (choice === "save" && !(await saveGlobal()))) return false;
          if (choice === "discard") populateConfigUI(state.config);
        }
      }
      if (currentTab === "tab-diag") { $("override-details").open = false; populateOverride(state.config); }
      if (currentTab === "tab-history") historyPanel?.leave();
      currentTab = target;
      document.querySelectorAll(".tab-btn").forEach(function (b) {
        const t = b.getAttribute("data-tab"), active = t === target || (t === "tab-home" && target === "tab-history") || (t === "tab-scenes" && target === "tab-thermal");
        b.classList.toggle("active", active);
        b.setAttribute("aria-pressed", String(active));
      });
      document.querySelectorAll(".tab-panel").forEach(function (p) { p.classList.toggle("active", p.id === target); });
      window.scrollTo?.(0, 0);
      if (target === "tab-home") pollTelemetry();
      if (target === "tab-history") historyPanel?.open();
      if (target === "tab-diag") { refreshLog(); if (profiles) void profiles.ensureLoaded(); }
      if (target === "tab-scenes" && profiles) await profiles.ensureLoaded();
      return true;
    } finally { navigating = false; }
  }
  var globalLeaveResolve;
  function finishGlobalLeave(choice) {
    if (!globalLeaveResolve) return;
    var resolve = globalLeaveResolve;
    globalLeaveResolve = null;
    $("global-leave").close();
    resolve(choice);
  }
  function confirmGlobalLeave() {
    return new Promise(function (resolve) {
      globalLeaveResolve = resolve;
      $("global-leave").showModal();
    });
  }
  function nativeSession(s, bit) {
    const n=s?.oplus?.native;
    return s?.version===UI_VERSION && s?.oplus?.matched && n?.automatic && n.ready && !!(n.armed & bit);
  }
  function sessionReady(s) {
    var age = s && Math.floor(Date.now() / 1000) - Number(s.ts);
    var h = s && s.hal || {};
    return s && s.running && age >= 0 && age <= 60 && s.sample_valid !== false && !s.effective_dry_run && s.state !== "sensor_missing" &&
      (s.source === "wired" ? h.wired_curr || h.true_bypass || nativeSession(s,10) : s.source === "wireless" && h.wireless_curr);
  }
  function openSession() {
    var s = state.status;
    if (!sessionReady(s)) return;
    $("session-amp").value = s.session_amp_ma > 0 ? s.session_amp_ma / 1000 : "";
    $("session-wall").value = s.session_wall_deci > 0 ? s.session_wall_deci / 10 : "";
    $("session-mode").value = s.session_mode === 1 ? "cc" : s.session_mode === 0 ? "thermal" : "";
    $("session-bypass").value = s.session_bypass === 1 ? "1" : s.session_bypass === 0 ? "0" : "";
    ["amp","wall","mode","bypass"].forEach(function(k){ $("session-row-"+k).hidden = $("session-"+k).value === ""; });
    const canBypass = s.source === "wired" && (s.hal.true_bypass === true || nativeSession(s,8));
    for (const k of ["amp","mode","wall","bypass"]) {
      $("session-add-"+k).disabled = !!s.oplus?.matched && !nativeSession(s,k==="bypass"?8:2);
    }
    $("session-bypass-option").textContent = s.oplus?.matched ? "请求原厂 PLC" : "请求真旁路";
    $("session-bypass-option").disabled = !canBypass;

    $("session-add").value="";
    $("session-sheet").showModal();
  }
  function submitSession(payload) {
    if (sessionSending || !sessionReady(state.status)) return;
    sessionSending = true;
    writeFileAtomic(MODDIR + "/runtime/session.request", payload).then(function (res) {
      if (res.errno === 0) $("session-sheet").close();
      showToast(res.errno === 0 ? "请求已提交，结果以守护进程状态为准" : "未能提交临时设置");
    }).finally(function () { sessionSending = false; });
  }

    function thermalPatch() {
      return {
        WALL_IDLE: $("cfg-wall-idle").value,
        WALL_SCREEN_ON: $("cfg-wall-screen").value,
        WALL_WIRELESS: $("cfg-wall-wls-en").checked ? $("cfg-wall-wls").value : "0",
        BAND: $("cfg-band").value,
        PRED_HORIZON_S: $("cfg-horizon").value,
        HARD_CUTOFF_TEMP: $("cfg-hard-cutoff").value,
        MAX_MA_WIRED: $("cfg-max-wired").value,
        MAX_MA_SCREEN_ON: $("cfg-max-screen").value,
        MAX_MA_WIRELESS: $("cfg-max-wls").value,
        MIN_SAFE_MA: $("cfg-min-safe").value,
        CC_MA: $("cfg-cc-ma").value,
        CC_BYPASS_THERMAL_WALL: $("cfg-cc-bypass-wall").checked ? "1" : "0"
      };
    }
  function nightTime(id) {
    const v = $(id).value;
    return /^(?:[01]\d|2[0-3]):[0-5]\d(?::[0-5]\d)?$/.test(v) ? v.slice(0, 5) : "";
  }
  function globalPatch() {
      return Object.assign(thermalPatch(), {
        THERMAL_SHADOW: $("cfg-shadow").checked ? "1" : "0",
        DRY_RUN: $("quick-dry-run").checked ? "1" : "0",
        CHARGE_MODE: globalMode,
        BYPASS_MANUAL: $("quick-bypass-manual").checked ? "1" : "0",
        BYPASS_AUTO_GAME: $("cfg-bypass-auto").checked ? "1" : "0",
        GAME_BYPASS_GRACE: $("cfg-game-grace").checked ? "1" : "0",
        GAME_BYPASS_GRACE_SEC: $("cfg-game-grace-sec").value,
        GAME_POLICY: $("cfg-game-policy").value,
        GAME_MAX_MA: $("cfg-game-max-ma").value,
        BYPASS_TEMP_ENABLE: $("cfg-bypass-temp-enable").checked ? "1" : "0",
        BYPASS_TEMP_ON: $("cfg-bypass-temp-on").value,
        BYPASS_TEMP_OFF: $("cfg-bypass-temp-off").value,
        BYPASS_LOW_SOC_GUARD: $("cfg-bypass-guard").checked ? "1" : "0",
        BYPASS_MIN_SOC: $("cfg-bypass-min-soc").value,
        BYPASS_PSEUDO_MA: $("cfg-bypass-ma").value,
        SOC_LIMIT_ENABLE: $("cfg-soc-enable").checked ? "1" : "0",
        SOC_MAX: $("cfg-soc-max").value,
        SOC_MIN: $("cfg-soc-min").value,
        SOC_PREFER_BYPASS: $("cfg-soc-prefer-bypass").checked ? "1" : "0",
        SOC_MIN_HOLD_SEC: $("cfg-soc-hold").value,
        NIGHT_ENABLE: $("cfg-night-enable").checked ? "1" : "0",
        NIGHT_START: nightTime("cfg-night-start") || "23:00",
        NIGHT_END: nightTime("cfg-night-end") || "07:00",
        NIGHT_MAX_MA: $("cfg-night-ma").value
      });

  }
  function validExact(el) {
    if (el.id === "exact-game-grace-sec" && (!/^\d+$/.test(el.value) || +el.value < 1 || +el.value > 300)) return false;
    return el.value !== "" && (!el.validity || el.validity.valid);
  }
  function exactIsValid() {
    return Object.keys(exactScales).every(function (key) {
      return (key === "wall-wls" && !$("cfg-wall-wls-en").checked) || validExact($("exact-"+key));
    });
  }
  async function saveGlobal() {
    if (globalSaving) return false;
    if (!configReady) { showToast(CONFIG_NOT_READY); return false; }
    if (!exactIsValid()) {
      const key = Object.keys(exactScales).find(k => (k !== "wall-wls" || $("cfg-wall-wls-en").checked) && !validExact($("exact-" + k)));
      const input = $("exact-" + key), group = input.closest?.("details");
      if (group) group.open = true;
      input.focus(); showToast(key === "game-grace-sec" ? "保持时长请输入 1–300 的整数秒" : "请检查温度或电流的精确输入"); return false;
    }
    var patch = globalPatch();
    if (patch.NIGHT_ENABLE === "1") {
      const start = nightTime("cfg-night-start"), end = nightTime("cfg-night-end");
      if (!start || !end || start === end) {
        $("group-night").open = true;
        $(!start ? "cfg-night-start" : "cfg-night-end").focus();
        showToast(!start || !end ? "请填写完整的夜间时段" : "夜间开始时间和结束时间不能相同");
        return false;
      }
    }
    if (Number(patch.SOC_MIN) >= Number(patch.SOC_MAX)) { $("group-soc").open = true; $("cfg-soc-min").focus(); showToast("复充下限必须低于停充上限"); return false; }
    globalSaving = true;
    $("btn-save-scenes").disabled = true;
    try {
      var res = await saveConfig(patch, "全局配置已保存");
      if (res.errno === 0) globalBaseline = JSON.stringify(patch);
      return res.errno === 0;
    } finally {
      globalSaving = false;
      syncConfigButtons();
    }
  }
  function requestReprobe() {
      execCmd("mkdir -p '" + MODDIR + "/runtime' && touch '" + REPROBE_PATH + "'").then(function (res) {
        showToast(res.errno === 0 ? "已触发硬件重新探测" : "触发探测失败: " + res.stderr);
        if (res.errno === 0) setTimeout(pollTelemetry, 1500);
      });
  }
  function afterOverrideSave(res) {
    if (res.errno !== 0) return;
    populateOverride(state.config);
    $("override-details").open = false;
    requestReprobe();
  }
  function bindEvents() {
    $("cfg-game-grace").addEventListener("change", function () {
      if (!$("cfg-game-grace").checked) syncExact("game-grace-sec");
      settingSummaries();
    });
    $("tab-thermal").addEventListener("change", settingSummaries);
    for (const kind of ["temp", "cpu", "power"]) {
      $("plot-" + kind).addEventListener("click", function () {
        for (const key of ["temp", "cpu", "power"]) {
          $(key + "-panel").hidden = key !== kind;
          $("plot-" + key).classList.toggle("active", key === kind);
          $("plot-" + key).setAttribute("aria-pressed", String(key === kind));
        }
      });
    }
    // WIRED_PILOT_BEGIN
    $("pilot-ok").addEventListener("change", () => {
      $("pilot-start").disabled = !$("pilot-ok").checked || !pilotReady(state.status);
    });
    async function pilotCommand(start) {
      const s = state.status;
      if (start && (!$("pilot-ok").checked || !pilotReady(s))) return;
      $("pilot-ok").checked = false;
      $("pilot-start").disabled = true;
      const command = start ? `adaptive-v1 ${s.pid} ${s.ts}\n` : "stop\n";
      const result = await writeFileAtomic(MODDIR + "/runtime/tide.request", command, 5000);
      showToast(result.errno ? "请求失败，请核对状态" : "已提交，请核对授权状态和节点回读");
    }
    $("pilot-start").addEventListener("click", () => pilotCommand(true));
    $("pilot-stop").addEventListener("click", () => pilotCommand(false));
    // WIRED_PILOT_END
    $("export-open").addEventListener("click", function () {
      $("diag-include-app").checked = false;
      $("diag-warsaw-row").hidden = !warsawDevice(state.status);
      $("diag-warsaw").checked = false;
      $("export-sheet").showModal();
    });
    $("export-cancel").addEventListener("click", function () { $("export-sheet").close(); });
    document.querySelectorAll(".tab-btn").forEach(function (btn) { btn.addEventListener("click", function () { navigate(btn.getAttribute("data-tab")); }); });
    $("global-back").addEventListener("click", function () { navigate("tab-scenes"); });
    $("current-rule").addEventListener("click", async function () {
      var pkg = state.status && state.status.profile_pkg;
      if (await navigate(pkg ? "tab-scenes" : "tab-thermal") && pkg && profiles) profiles.openApp(pkg);
    });
    $("session-add").addEventListener("change", function(e){
      var k=e.target.value;
      if (["amp","wall","mode","bypass"].includes(k)) { $("session-row-"+k).hidden=false; $("session-"+k).focus(); }
      e.target.value="";
    });
    $("session-open").addEventListener("click", openSession);
    $("session-cancel").addEventListener("click", function () { $("session-sheet").close(); });
    $("session-clear").addEventListener("click", function () { submitSession("clear\n"); });
    $("session-form").addEventListener("submit", function (e) {
      e.preventDefault();
      const current = state.status;
      if (current?.oplus?.matched && ((!nativeSession(current,2) && ["amp","wall","mode"].some(k=>$("session-"+k).value)) ||
          (!nativeSession(current,8) && $("session-bypass").value))) {
        showToast("该原厂接口当前不可用，请重新打开临时调整"); return;
      }
      if ($("session-bypass").value === "1" && !nativeSession(current,8) && (current?.source !== "wired" || !current?.hal?.true_bypass)) {
        showToast("当前没有可用的有线真旁路，请重新打开临时调整"); return;
      }
      var payload = [["amp_ma", "amp", 1000], ["wall_deci", "wall", 10], ["mode", "mode"], ["bypass", "bypass"]].flatMap(function (f) {
        var val = $("session-" + f[1]).value;
        return val === "" ? [] : [f[0] + "=" + (f[2] ? Math.round(Number(val)*f[2]) : val)];
      });
      submitSession(payload.length ? payload.join("\n") + "\n" : "clear\n");
    });

    /* Live slider label updates */
    document.querySelectorAll('input[type="range"]').forEach(function (el) {
      el.addEventListener("input", syncLabels);
    });
    $("cfg-wall-wls-en").addEventListener("change", syncLabels);

    /* Quick Home controls */
    $("btn-manual-charge").addEventListener("click", function () {
      var action = updateChargeButton();
      if ((action !== "start" && action !== "stop") || pendingCharge) return;
      pendingCharge = { action: action, until: Date.now() + 60000 };
      updateChargeButton();
      writeFileAtomic(MODDIR + "/runtime/charge.request", action + "\n").then(function (res) {
        if (res.errno !== 0) {
          pendingCharge = null;
          updateChargeButton();
          showToast("充电指令发送失败");
        }
      });
    });
    [$("mode-btn-thermal"), $("mode-btn-cc")].forEach(function (btn) {
      btn.addEventListener("click", function () { showGlobalMode(btn.getAttribute("data-mode")); });
    });
    Object.keys(exactScales).forEach(function (key) {
      $("cfg-"+key).addEventListener("input", function () { syncExact(key); });
      $("exact-"+key).addEventListener("input", function (e) {
        if (validExact(e.target)) { $("cfg-"+key).value = String(Math.round(Number(e.target.value)*exactScales[key])); syncLabels(); }
      });
    });
    ["save","discard","cancel"].forEach(function (choice) {
      $("global-leave-"+choice).addEventListener("click", function () { finishGlobalLeave(choice); });
    });
    $("global-leave").addEventListener("cancel", function (e) { e.preventDefault(); finishGlobalLeave("cancel"); });
    $("btn-save-scenes").addEventListener("click", saveGlobal);
    $("config-retry").addEventListener("click", loadInitialConfig);

    /* Diag controls */
    $("btn-reprobe").addEventListener("click", requestReprobe);

    $("btn-save-override").addEventListener("click", function () {
      var ovEn = $("cfg-hal-ov-en").checked;
      var wNode = $("cfg-hal-wired-node").value.trim();
      var wlsNode = $("cfg-hal-wls-node").value.trim();
      var stopNode = $("cfg-hal-stop-node").value.trim();
      if (state.status?.hal?.backend?.startsWith("oplus:pjx110:")) { showToast("一加后端不使用手动节点覆写"); return; }
      if (ovEn && !wNode && !wlsNode && !stopNode) { showToast("请填写至少一个已确认的控制节点"); return; }
      if ([wNode,wlsNode,stopNode].some(function(path){return path && !/^\/sys\/[^\r\n]+$/.test(path);}) ||
          [$("cfg-hal-stop-on"), $("cfg-hal-stop-off")].some(function(el){return /[\r\n]/.test(el.value);})) {
        showToast("请检查节点路径和写入值"); return;
      }
      if ($("cfg-hal-stop-bypass").checked && (!stopNode || stopNode.includes("input_suspend"))) {
        showToast("输入挂起不能作为真旁路"); return;
      }
      if (ovEn && !window.confirm("手动覆写可能启用充电控制。请先确认节点、单位与恢复值均已在本机验证。继续保存？")) return;
      saveConfig({
        HAL_OVERRIDE_ENABLE: ovEn ? "1" : "0",
        HAL_WIRED_NODE: wNode,
        HAL_WIRED_UNIT: $("cfg-hal-wired-unit").value,
        HAL_WIRELESS_NODE: wlsNode,
        HAL_WIRELESS_UNIT: $("cfg-hal-wls-unit").value,
        HAL_STOP_NODE: stopNode,
        HAL_STOP_ON_VAL: $("cfg-hal-stop-on").value.trim() || "0",
        HAL_STOP_OFF_VAL: $("cfg-hal-stop-off").value.trim() || "1",
        HAL_STOP_IS_BYPASS: $("cfg-hal-stop-bypass").checked ? "1" : "0"
      }, "覆写配置已保存").then(afterOverrideSave);
    });

    $("btn-auto-nodes").addEventListener("click", function () {
      saveConfig({HAL_OVERRIDE_ENABLE:"0"}, "已保存自动适配设置").then(afterOverrideSave);
    });
    $("btn-cancel-override").addEventListener("click", function () {
      populateOverride(state.config);
      $("override-details").open = false;
    });
    $("btn-refresh-log").addEventListener("click", refreshLog);

    $("btn-export-diag").addEventListener("click", function () {
      $("export-sheet").close();
      exportDiagnostics();
    });
    $("diag-app-refresh").addEventListener("click", async function () {
      if (profiles) await profiles.load(true);
    });
  }

  /* Export internals for automated verification tests */
  window.__CP_UI__ = {
    parseConfigText: parseConfigText,
    serializeConfig: serializeConfig,
    parseGamesText: parseGamesText,
    parseHistoryCsv: parseHistoryCsv,
    loadInitialConfig: loadInitialConfig,
    pollTelemetry: pollTelemetry,
    refreshLog: refreshLog,
    state: state
  };

  var compat = null, opMonitor = null, historyPanel = null;
  function boot() {
    bindEvents();
    if (window.mountHistory) historyPanel = window.mountHistory({moddir:MODDIR, exec:execCmd, navigate,
      cleared: () => { lastChartText = null; state.history = []; renderChart([]); }});
    if (window.mountOplus) opMonitor = window.mountOplus({
      getStatus: () => state.status, grid, moddir: MODDIR, version: UI_VERSION,
      openDiagnostics: () => navigate("tab-diag"), exec: cmd => execCmd(cmd, 15000),
      nativeRequest: (pid, stamp, on) => writeFileAtomic(MODDIR + "/runtime/pjx110.control0", `v2 ${pid} ${stamp} ${on} 0 0\n`, 15000),
      schedule: (pid, on) => writeFileAtomic(MODDIR + "/runtime/pjx110.compare", `${pid} ${on}\n`, 15000)
    });
    if (window.ChargePilotCompat) {
      compat = window.ChargePilotCompat.mount({getStatus: () => state.status, exec: execCmd, save: saveSnapshot, grid, moddir: MODDIR});
    }
    renderChart([]);
    renderApps(appStats);
    renderVersions(null);
    if (window.ChargePilotProfiles) {
      profiles = window.ChargePilotProfiles.mount({ isOplus: () => !!state.status?.oplus?.matched, moddir: MODDIR, exec: execCmd, encode: toBase64, parseConfig: parseConfigText, onStats: renderApps, onGlobal: function () { navigate("tab-thermal"); } });
    }
    loadInitialConfig().then(function () {
      return pollTelemetry();
    });
    if (!window.__CP_NO_AUTOPOLL__) {
      var timer = null;
      function schedulePoll() {
        clearTimeout(timer);
        if (document.hidden) return;
        const s = state.status;
        const delay = s?.game_grace_sec > 0 ? 1000 : s?.running && s.source === "none" ? 10000 : 3000;
        timer = setTimeout(() => pollTelemetry().finally(schedulePoll), delay);
      }
      document.addEventListener("visibilitychange", function () {
        clearTimeout(timer);
        if (!document.hidden) pollTelemetry().finally(schedulePoll);
      });
      schedulePoll();
    }
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", boot);
  } else {
    boot();
  }
})();
