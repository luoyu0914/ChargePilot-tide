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

  function execCmd(cmd) {
    if (typeof window.__CP_MOCK_EXEC__ === "function") {
      return Promise.resolve(window.__CP_MOCK_EXEC__(cmd));
    }
    if (typeof window.ksu !== "undefined" && typeof window.ksu.exec === "function") {
      return new Promise(function (resolve) {
        var cbName = "__cp_cb_" + Date.now() + "_" + (++state.cbSeq);
        window[cbName] = function (errno, stdout, stderr) {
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
        };
        try {
          window.ksu.exec(cmd, "{}", cbName);
        } catch (err) {
          delete window[cbName];
          resolve({ errno: 1, stdout: "", stderr: String(err) });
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

  function writeFileAtomic(path, content) {
    var b64 = toBase64(content);
    var dir = path.slice(0, path.lastIndexOf("/"));
    var cmd =
      "mkdir -p '" + dir + "' && printf '%s' '" + b64 + "' | base64 -d > '" + path + ".tmp.$$' && mv -f '" + path + ".tmp.$$' '" + path + "'";
    writeQueue = writeQueue.then(function () {
      return execCmd(cmd);
    }, function () {
      return execCmd(cmd);
    });
    return writeQueue;
  }

  function parseConfigText(txt) {
    var cfg = {
      DRY_RUN: "0",
      CHARGE_MODE: "thermal",
      POLL_SEC: "3",
      UNPLUG_POLL_SEC: "15",
      WALL_IDLE: "430",
      WALL_SCREEN_ON: "400",
      WALL_WIRELESS: "0",
      BAND: "10",
      PRED_HORIZON_S: "45",
      HARD_CUTOFF_TEMP: "470",
      MAX_MA_WIRED: "12000",
      MAX_MA_SCREEN_ON: "6000",
      MAX_MA_WIRELESS: "5000",
      MIN_SAFE_MA: "1000",
      CC_MA: "6000",
      CC_BYPASS_THERMAL_WALL: "0",
      BYPASS_MANUAL: "0",
      BYPASS_AUTO_GAME: "1",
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
      if ((v.startsWith('"') && v.endsWith('"')) || (v.startsWith("'") && v.endsWith("'"))) {
        v = v.slice(1, -1);
      }
      cfg[k] = v;
    }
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
      rows.push({
        ts: Number(cols[0]) || 0,
        temp: Number(cols[1]) || 0,
        pred: Number(cols[2]) || 0,
        wall: Number(cols[3]) || 42,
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
  }

  var globalMode = "thermal", globalBaseline = "", globalSaving = false;
  var exactScales = {"wall-idle":10,"wall-screen":10,"wall-wls":10,band:10,"hard-cutoff":10,
    "max-wired":1000,"max-screen":1000,"max-wls":1000,"min-safe":1000,"cc-ma":1000,
    "bypass-temp-on":10,"bypass-temp-off":10,"game-max-ma":1000,"bypass-ma":1000,"night-ma":1000};
  function showGlobalMode(mode) {
    globalMode = mode === "cc" ? "cc" : "thermal";
    $("mode-btn-thermal").classList.toggle("active", globalMode === "thermal");
    $("mode-btn-cc").classList.toggle("active", globalMode === "cc");
  }
  function syncExact(key) { $("exact-"+key).value = String(Number($("cfg-"+key).value) / exactScales[key]); }
  function populateConfigUI(cfg) {
    $("quick-dry-run").checked = cfg.DRY_RUN === "1";
    $("quick-bypass-manual").checked = cfg.BYPASS_MANUAL === "1";

    showGlobalMode(cfg.CHARGE_MODE);

    $("cfg-wall-idle").value = cfg.WALL_IDLE || "430";
    $("cfg-wall-screen").value = cfg.WALL_SCREEN_ON || "400";
    var wlsVal = Number(cfg.WALL_WIRELESS || "0");
    $("cfg-wall-wls-en").checked = wlsVal >= 300;
    $("cfg-wall-wls").value = wlsVal >= 300 ? String(wlsVal) : "410";
    $("cfg-band").value = cfg.BAND || "10";
    $("cfg-horizon").value = cfg.PRED_HORIZON_S || "45";
    $("cfg-hard-cutoff").value = cfg.HARD_CUTOFF_TEMP || "470";

    $("cfg-max-wired").value = cfg.MAX_MA_WIRED || "12000";
    $("cfg-max-screen").value = cfg.MAX_MA_SCREEN_ON || "6000";
    $("cfg-max-wls").value = cfg.MAX_MA_WIRELESS || "5000";
    $("cfg-min-safe").value = cfg.MIN_SAFE_MA || "1000";
    $("cfg-cc-ma").value = cfg.CC_MA || "6000";
    $("cfg-cc-bypass-wall").checked = cfg.CC_BYPASS_THERMAL_WALL === "1";

    $("cfg-bypass-auto").checked = cfg.BYPASS_AUTO_GAME === "1";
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

  function stateLabelMap(st) {
    var map = {
      unplugged: ["未插电", ""],
      hard_cutoff: ["硬红线保护", "danger"],
      manual_stop: ["已手动停充", "warn"],
      soc_limit_bypass: ["上限旁路维持", "ok"],
      soc_limit_stop: ["上限停充保持", "warn"],
      bypass_active: ["旁路直供中", "ok"],
      temp_bypass: ["温控旁路中", "ok"],
      sensor_missing: ["测温失败（显示上次读数）", "warn"],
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
    var action = live && s.state !== "sensor_missing" && !s.effective_dry_run && (s.source === "wired" || s.source === "wireless") && s.manual_charge_action;
    if (pendingCharge && (action !== pendingCharge.action || Date.now() > pendingCharge.until)) pendingCharge = null;
    var btn = $("btn-manual-charge");
    btn.disabled = !!pendingCharge || (action !== "start" && action !== "stop");
    btn.textContent = pendingCharge ? "等待执行…" : action === "start" ? "开始充电" : action === "stop" ? "停止充电" : "暂不可用";
    $("manual-charge-hint").textContent = !live ? "等待守护进程状态" : s.source === "none" ? "请先连接充电器" : s.effective_dry_run ? "试运行模式不控制硬件" : btn.disabled && !pendingCharge ? "当前保护状态或设备不支持手动切换" : "手动切换不会修改电量上下限";
    return action;
  }

  function renderStatus(s) {
    if (!s) return;
    $("ap-active").textContent = "当前匹配：" + (s.profile_pkg ? s.profile_pkg + (s.profile_category ? " · " + s.profile_category : "") +
      (s.profile_retained ? "（锁屏保留）" : "") : "无");
    $("hdr-device").textContent =
      (s.device || "unknown") + " · " + ((s.hal && s.hal.backend) || "unknown") + " · v" + (s.version || "1.0.0");

    var pill = $("hdr-state-pill");
    var stInfo = stateLabelMap(s.state);
    var nowSec = Math.floor(Date.now() / 1000);
    var ageSec = (s.ts && Number(s.ts) > 1000000000) ? (nowSec - Number(s.ts)) : 0;
    var stale = Boolean(s.running && (ageSec > 60 || ageSec < 0));
    var historical = stale || !s.running;
    var sampleMissing = s.state === "sensor_missing";
    if (stale) {
      var mins = Math.max(1, Math.floor(ageSec / 60));
      pill.textContent = "心跳超时 (" + mins + "分钟前)";
      pill.className = "status-pill danger";
    } else if (!s.running) {
      pill.textContent = "守护未运行";
      pill.className = "status-pill danger";
    } else {
      pill.textContent = stInfo[0];
      pill.className = "status-pill " + stInfo[1];
    }

    var banner = $("dry-run-banner");
    if (stale) {
      banner.classList.remove("hidden");
      $("dry-run-banner-text").textContent =
        "守护进程状态已超过 " + ageSec + " 秒未更新，可能异常退出或挂起；请前往诊断页查看日志或重启模块。";
    } else if (s.effective_dry_run) {
      banner.classList.remove("hidden");
      $("dry-run-banner-text").textContent = s.auto_dry_run
        ? "未探测到可写充电控制节点，已自动降级为 Dry-Run 观测模式（可在诊断页配置手动覆写）。"
        : "当前已启用 Dry-Run 试运行模式：所有决策仅记录展示，不写入硬件节点。";
    } else {
      banner.classList.add("hidden");
    }

    $("m-temp").textContent = !sampleMissing && Number.isFinite(s.temp_c) ? s.temp_c.toFixed(1) + " °C" : "—";
    $("m-pred").textContent =
      sampleMissing ? "—" : "预测: " + Number(s.pred_temp_c || 0).toFixed(1) + "°C (" + Number(s.slope_c_min || 0).toFixed(2) + "°C/分)";
    var currentAvailable = !sampleMissing && s.current_valid !== false && Number.isFinite(s.current_ma);
    $("m-curr").textContent = currentAvailable ? s.current_ma + " mA" : "—";
    var v = s.voltage_mv ? (s.voltage_mv / 1000).toFixed(2) : "--";
    var w = currentAvailable && s.voltage_mv > 0 && Number.isFinite(s.power_mw) ? (s.power_mw / 1000).toFixed(1) : "--";
    $("m-power").textContent = sampleMissing ? "—" : v + " V · " + w + " W";
    $("m-target").textContent = !sampleMissing && s.target_ma >= 0 ? s.target_ma + " mA" : "—";
    $("m-target-label").textContent = historical ? "上次上限 / 温墙" : s.effective_dry_run ? "计划上限 / 温墙" : "请求上限 / 温墙";
    $("m-wall").textContent = sampleMissing ? "—" : "策略温墙: " + Number(s.active_wall_c || 0).toFixed(1) + " °C";
    $("m-soc").textContent = !sampleMissing && s.soc != null ? s.soc + " %" : "—";
    $("m-scene").textContent = sampleMissing ? "—" : (s.protocol || s.source || "--") + " · " + (s.screen || "--");
    $("overview-state").textContent = sampleMissing ? "采样中断 · 暂无实时读数" : historical ? "状态未更新 · 历史读数" : s.effective_dry_run ? "仅观察 · 未控制充电" : stInfo[0];
    $("m-reason").textContent = (s.profile_pkg ? s.profile_pkg + (s.profile_category ? " · " + s.profile_category : "") : "全局默认") + (s.session_active ? " · 本次临时调整" : "");
    $("overview-reason").textContent = (stInfo[0] + (s.reason ? " · " + s.reason : ""));
    $("session-open").disabled = !sessionReady(s);
    $("session-status").textContent = sampleMissing ? "等待电池采样恢复" : historical ? "等待守护进程更新" : s.effective_dry_run ? "仅观察，临时调整不可用" : s.session_active ? "临时调整已保存于本次充电会话" : !sessionReady(s) ? "需连接受支持的电源并启用充电控制" : "当前跟随策略";
    var hs = s.hal || {}, wired = s.source === "wired", node = wired ? hs.wired_node : hs.wireless_node;
    var readback = wired ? s.wired_readback : s.wireless_readback;
    $("diag-reason").textContent = (historical ? "历史状态 · " : s.effective_dry_run ? "仅观察 · " : "") + stInfo[0] + " · " + (s.reason || "原因未确定");
    var diag = $("diag-values"); diag.textContent = "";
    [[s.effective_dry_run ? "计划上限" : "模块请求上限", !sampleMissing && s.target_ma >= 0 ? s.target_ma + " mA" : "—"],
      [historical ? "上次节点回读" : "节点回读", !sampleMissing && node && (wired || s.source === "wireless") && Number.isFinite(readback) && readback >= 0 ? readback + " " + (wired ? hs.wired_unit : hs.wireless_unit) : "—"],
      [sampleMissing ? "电池采样不可用" : historical ? "上次电池采样" : "电池实测", !currentAvailable ? "—" : s.current_ma + " mA · " + w + " W"]].forEach(function (pair) {
        var d = document.createElement("div"); d.className = "kv-item"; d.textContent = pair.join("："); diag.appendChild(d);
      });

    if (s.hal) {
      var bpBadge = $("badge-bypass-cap");
      if (s.hal.true_bypass) {
        bpBadge.textContent = "支持真旁路";
        bpBadge.className = "badge ok";
        $("quick-bypass-hint").textContent = "真旁路直供可用（有线）";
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
      ["守护进程 PID", s.running ? String(s.pid) : "未运行"],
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
      ["有线连续限流", hal.wired_curr, hal.wired_node ? hal.wired_node + " (" + hal.wired_unit + ")" : "未发现"],
      ["无线连续限流", hal.wireless_curr, hal.wireless_node ? hal.wireless_node + " (" + hal.wireless_unit + ")" : "未发现"],
      ["真旁路直供", hal.true_bypass, hal.bypass_node || "未发现"],
      ["厂商 / 伪旁路", hal.pseudo_bypass, hal.micharge_bypass ? "IMiCharge HAL + 限流" : "未发现"],
      ["独立停充开关", hal.charge_disable, hal.micharge_stop ? "IMiCharge HAL" : (hal.stop_node || "未发现")],
      ["输入挂起 (非旁路)", hal.input_suspend, hal.input_suspend ? (hal.stop_node || "仅用于停充回退") : "未使用"]
    ];
    caps.forEach(function (row) {
      var tr = document.createElement("tr");
      var td1 = document.createElement("td");
      td1.textContent = row[0];
      var td2 = document.createElement("td");
      var sp = document.createElement("span");
      sp.className = "badge " + (row[1] ? "ok" : "");
      sp.textContent = row[1] ? "支持" : "无";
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
      $("power-svg").innerHTML = '<text x="180" y="88" text-anchor="middle">等待功率样本</text>';
      $("chart-meta").textContent = "当前样本数: " + (rows ? rows.length : 0);
      return;
    }

    var now = rows[rows.length-1].ts, start = now - 300;
    rows = rows.filter(function(r){return r.ts >= start && r.ts <= now;});
    var x = function(t){return 38+(t-start)*282/300;};
    function draw(node,left,right,min,max,imax,series){
      var y=function(v){return 128-(v-min)*106/(max-min);};
      var markup='<text x="5" y="12">'+left+'</text><text x="355" y="12" text-anchor="end">'+right+'</text>';
      for(var i=0;i<=4;i++){
        var val=min+(max-min)*i/4, py=y(val);
        markup+='<path d="M38 '+py+'H320" stroke="var(--border)"/><text x="33" y="'+(py+3)+'" text-anchor="end">'+Number(val.toFixed(1))+'</text>';
        if(imax) markup+='<text x="325" y="'+(py+3)+'">'+Number((i*imax/4).toFixed(1))+'</text>';
      }
      if(min<0&&max>0) markup+='<path d="M38 '+y(0)+'H320" stroke="var(--muted)" stroke-dasharray="3 3"/>';
      for(var m=0;m<=5;m++) markup+='<text x="'+x(start+m*60)+'" y="151" text-anchor="middle">'+(m===5?'最新':'−'+(5-m)+'分')+'</text>';
      series.forEach(function(line){
        var path='',last=null;rows.forEach(function(r){var v=line[0](r);if(v==null||!Number.isFinite(v)){last=null;return;}path+=(last===null||r.ts-last>60?' M':' L')+x(r.ts).toFixed(1)+' '+y(v).toFixed(1);last=r.ts;});
        markup+='<path d="'+path+'" fill="none" stroke="'+line[1]+'" stroke-width="2"/>';
      });node.innerHTML=markup;
    }
    var lo=Math.min(30,...rows.map(r=>Math.min(r.temp,r.pred))),hi=Math.max(42,...rows.map(r=>Math.max(r.temp,r.pred,r.wall))), imax=Math.max(2,...rows.map(r=>Math.abs(r.curr)/1000));
    draw(svg,'°C','A',lo,hi,imax,[[r=>r.temp,'#ef4444'],[r=>r.pred,'#ac71d2'],[r=>r.curr === null ? null : lo+Math.abs(r.curr)/1000/imax*(hi-lo),'#3b82f6'],[r=>r.wall,'#d97706']]);
    var power=$("power-svg"), watts=rows.map(r=>r.power).filter(Number.isFinite);
    if (watts.length < 2) power.innerHTML='<text x="180" y="88" text-anchor="middle">等待新版本功率样本</text>';
    else draw(power,'W','',Math.min(-5,...watts),Math.max(10,...watts),0,[[r=>r.power,'#159882']]);
    $("chart-meta").textContent="最近 5 分钟窗口 · " + rows.length + " 点（相对最新采样）";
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
      execCmd("cat '" + STATUS_PATH + "' 2>/dev/null"),
      chartVisible ? execCmd("tail -n 121 '" + HISTORY_PATH + "' 2>/dev/null") : null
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
      if (!state.status) {
        $("overview-state").textContent = "未收到守护进程状态";
        $("overview-reason").textContent = "";
        $("m-reason").textContent = "";
        $("current-rule").disabled = true;
        $("session-status").textContent = "等待守护进程更新";
        $("diag-reason").textContent = "暂无状态数据";
        ["diag-values","diag-device-kv","diag-cap-tbody"].forEach(function (id) { $(id).textContent = ""; });
        ["m-temp","m-pred","m-curr","m-power","m-target","m-wall","m-soc","m-scene"].forEach(function (id) { $(id).textContent = "—"; });
      } else $("current-rule").disabled = false;
      updateChargeButton();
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

  function refreshLog() {
    return execCmd("tail -n 80 '" + LOG_PATH + "' 2>/dev/null").then(function (res) {
      $("diag-log-box").textContent = res.stdout || "暂无日志记录";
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
      currentTab = target;
      document.querySelectorAll(".tab-btn").forEach(function (b) {
        var t = b.getAttribute("data-tab"); b.classList.toggle("active", t === target || (t === "tab-scenes" && target === "tab-thermal"));
      });
      document.querySelectorAll(".tab-panel").forEach(function (p) { p.classList.toggle("active", p.id === target); });
      if (target === "tab-home") pollTelemetry();
      if (target === "tab-diag") refreshLog();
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
  function sessionReady(s) {
    var age = s && Math.floor(Date.now() / 1000) - Number(s.ts);
    var h = s && s.hal || {};
    return s && s.running && age >= 0 && age <= 60 && !s.effective_dry_run && s.state !== "sensor_missing" &&
      (s.source === "wired" ? h.wired_curr || h.true_bypass : s.source === "wireless" && h.wireless_curr);
  }
  function openSession() {
    var s = state.status;
    if (!sessionReady(s)) return;
    $("session-amp").value = s.session_amp_ma > 0 ? s.session_amp_ma / 1000 : "";
    $("session-wall").value = s.session_wall_deci > 0 ? s.session_wall_deci / 10 : "";
    $("session-mode").value = s.session_mode === 1 ? "cc" : s.session_mode === 0 ? "thermal" : "";
    $("session-bypass").value = s.session_bypass === 1 ? "1" : s.session_bypass === 0 ? "0" : "";
    ["amp","wall","mode","bypass"].forEach(function(k){ $("session-row-"+k).hidden = $("session-"+k).value === ""; });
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
  function globalPatch() {
      return Object.assign(thermalPatch(), {
        DRY_RUN: $("quick-dry-run").checked ? "1" : "0",
        CHARGE_MODE: globalMode,
        BYPASS_MANUAL: $("quick-bypass-manual").checked ? "1" : "0",
        BYPASS_AUTO_GAME: $("cfg-bypass-auto").checked ? "1" : "0",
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
        NIGHT_START: $("cfg-night-start").value || "23:00",
        NIGHT_END: $("cfg-night-end").value || "07:00",
        NIGHT_MAX_MA: $("cfg-night-ma").value
      });

  }
  function validExact(el) { return el.value !== "" && (!el.validity || el.validity.valid); }
  function exactIsValid() {
    return Object.keys(exactScales).every(function (key) {
      return (key === "wall-wls" && !$("cfg-wall-wls-en").checked) || validExact($("exact-"+key));
    });
  }
  async function saveGlobal() {
    if (globalSaving) return false;
    if (!configReady) { showToast(CONFIG_NOT_READY); return false; }
    if (!exactIsValid()) { showToast("请检查温度或电流的精确输入"); return false; }
    var patch = globalPatch();
    if (Number(patch.SOC_MIN) >= Number(patch.SOC_MAX)) { showToast("复充下限必须低于停充上限"); return false; }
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
      if (ovEn && !wNode && !wlsNode && !stopNode) { showToast("请填写至少一个已确认的控制节点"); return; }
      if ([wNode,wlsNode,stopNode].some(function(path){return path && !/^\/sys\/[^\r\n]+$/.test(path);}) ||
          [$("cfg-hal-stop-on"), $("cfg-hal-stop-off")].some(function(el){return /[\r\n]/.test(el.value);})) {
        showToast("请检查节点路径和写入值"); return;
      }
      if ($("cfg-hal-stop-bypass").checked && (!stopNode || stopNode.includes("input_suspend"))) {
        showToast("输入挂起不能作为真旁路"); return;
      }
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
      var ts = Math.floor(Date.now() / 1000);
      var outPath = "/sdcard/Download/charge_pilot_diag_" + ts + ".json";
      execCmd("tail -n 60 '" + LOG_PATH + "' 2>/dev/null").then(function (logRes) {
        var snapshot = JSON.stringify({
          exported_at: new Date().toISOString(),
          status: state.status,
          config: configReady ? state.config : null,
          games: state.games,
          log_tail: String((logRes && logRes.stdout) || "").split(/\r?\n/).filter(Boolean)
        }, null, 2);
        return writeFileAtomic(outPath, snapshot);
      }).then(function (res) {
        showToast(res.errno === 0 ? "诊断快照已导出至 " + outPath : "导出失败: " + res.stderr);
      });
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

  function boot() {
    bindEvents();
    if (window.ChargePilotProfiles) {
      profiles = window.ChargePilotProfiles.mount({ moddir: MODDIR, exec: execCmd, encode: toBase64, parseConfig: parseConfigText, onGlobal: function () { navigate("tab-thermal"); } });
    }
    loadInitialConfig().then(function () {
      return pollTelemetry();
    });
    if (!window.__CP_NO_AUTOPOLL__) {
      var timer = null;
      function syncPolling() {
        if (timer !== null) clearInterval(timer);
        timer = document.hidden ? null : setInterval(pollTelemetry, 3000);
      }
      document.addEventListener("visibilitychange", function () {
        syncPolling();
        if (!document.hidden) pollTelemetry();
      });
      syncPolling();
    }
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", boot);
  } else {
    boot();
  }
})();
