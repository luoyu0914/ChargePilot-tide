/* The WebUI edits only app-rules.conf. Cloud history and games.list are inputs. */
(function () {
  "use strict";
  const globalCategory = "global";
  const builtins = ["game", "image", "read"];
  const categoryName = /^[a-z][a-z0-9_-]{0,30}$/;
  const packageName = /^(?=.{1,127}$)[a-zA-Z][a-zA-Z0-9_]*(?:\.[a-zA-Z][a-zA-Z0-9_]*)+$/;
  const bit = ["0", "1"];
  const fields = {
    WALL: ["温墙（0.1 °C）", [300, 520]],
    MAX_MA_WIRED: ["有线上限（mA）", [500, 25000]],
    MAX_MA_SCREEN_ON: ["亮屏上限（mA）", [500, 25000]],
    MAX_MA_WIRELESS: ["无线上限（mA）", [500, 15000]],
    MODE: ["充电模式", ["thermal", "cc"]],
    CC_MA: ["恒流目标（mA）", [500, 25000]],
    CC_BYPASS_THERMAL_WALL: ["恒流跳过日常温墙（不跳过硬红线）", bit],
    BYPASS: ["旁路策略", ["none", "prefer"]],
    ALLOW_PSEUDO: ["允许伪旁路", bit],
    KEEP_LOCKED: ["锁屏后保留策略", bit],
    KEEP_MIN: ["锁屏保留时间（分钟）", [1, 240]],
    NIGHT_EXCEPTION: ["夜间限流例外", bit]
  };
  const words = {"0": "关闭", "1": "开启", thermal: "动态温控", cc: "恒流", none: "不优先", prefer: "优先旁路"};
  const catLabel = c => c === "game" ? "游戏 (game)" : c === "image" ? "图像 (image)" : c === "read" ? "阅读 (read)" : c;
  const tokens = s => s.replace(/\s*#.*$/, "").trim().split(/\s+/);
  const own = (obj, key) => Object.prototype.hasOwnProperty.call(obj, key);
  const validName = (s, n) => typeof n === "string" && (s === "app" ? packageName : categoryName).test(n);
  function applicable(scope, key) {
    return own(fields, key) ? scope === "app" || key !== "NIGHT_EXCEPTION" : scope === "app" && ["CATEGORY", "DELETED"].includes(key);
  }
  function valid(scope, key, value) {
    if (!applicable(scope, key) || typeof value !== "string") return false;
    if (key === "CATEGORY") return scope === "app" && categoryName.test(value);
    if (key === "DELETED") return scope === "app" && bit.includes(value);
    const range = fields[key][1];
    return typeof range[0] === "number" ? /^\d+$/.test(value) && +value >= range[0] && +value <= range[1] : range.includes(value);
  }
  function parseRules(text) {
    if (new TextEncoder().encode(text).length > 2 * 1024 * 1024 || text.includes("\0")) throw Error("规则文件过大或并非文本");
    const doc = {order: ["game"], category: new Map(), app: new Map()};
    for (const line of text.split(/\r?\n/)) {
      const [scope, name, key, value, ...extra] = tokens(line);
      if (scope === "order") {
        const list = tokens(line).slice(1);
        if (!list.length || list.length > 32 || list.some(c => !categoryName.test(c)) || new Set(list).size !== list.length) throw Error("分类顺序格式不正确");
        doc.order = list;
      } else if (["category", "app"].includes(scope) && (own(fields, key) || ["CATEGORY", "DELETED"].includes(key))) {
        if (!validName(scope, name) || extra.length || !valid(scope, key, value)) throw Error("规则格式不正确：" + line);
        if (!doc[scope].has(name)) doc[scope].set(name, Object.create(null));
        doc[scope].get(name)[key] = value;
      }
    }
    if (doc.app.size > 1024 || doc.category.size > 64) throw Error("超出规则容量（1024 个应用，64 个分类）");
    return doc;
  }
  // Patch only edited directives, including duplicates. Preserve unrelated rules,
  // comments and unknown keys for forward compatibility.
  function patch(text, scope, name, changes) {
    let lines = text.split(/\r?\n/);
    if (lines[lines.length - 1] === "") lines.pop();
    const order = scope === "order";
    if (order) {
      if (!changes.length || changes.length > 32 || new Set(changes).size !== changes.length || changes.some(c => !categoryName.test(c))) throw Error("请输入不超过 32 个不重复的分类，以空格分隔");
    } else {
      if (!["category", "app"].includes(scope) || !validName(scope, name)) throw Error("包名或分类标识无效");
      for (const [k, v] of Object.entries(changes)) {
        if (!applicable(scope, k) || (v !== "" && !valid(scope, k, v))) throw Error("无效值：" + k);
      }
    }
    lines = lines.filter(line => {
      const [s, n, k] = tokens(line);
      return s !== scope || (!order && (n !== name || !own(changes, k)));
    });
    if (order) lines.push("order " + changes.join(" "));
    else for (const [k, v] of Object.entries(changes)) if (v !== "") lines.push([scope, name, k, v].join(" "));
    return lines.length ? lines.join("\n") + "\n" : "";
  }
  function sources(cloud, games) {
    const result = new Map();
    function entry(pkg) {
      if (!result.has(pkg)) result.set(pkg, {legacy: false, cloud: new Map()});
      return result.get(pkg);
    }
    let rows = 0;
    for (const line of cloud.split(/\r?\n/)) {
      const [pkg, cat, flag, ...extra] = tokens(line);
      if (!pkg) continue;
      if (!packageName.test(pkg) || !categoryName.test(cat || "") || !["active", "removed"].includes(flag) || extra.length) throw Error("云端名单格式不正确");
      if (++rows > 8192) throw Error("云端名单超出 8192 条");
      entry(pkg).cloud.set(cat, flag);
    }
    for (const line of games.split(/\r?\n/)) {
      const [pkg] = tokens(line);
      if (packageName.test(pkg)) entry(pkg).legacy = true;
    }
    return result;
  }
  function categories(doc, src) {
    const names = new Set([...builtins, ...doc.category.keys()]);
    for (const app of doc.app.values()) if (app.CATEGORY) names.add(app.CATEGORY);
    for (const entry of src.values()) for (const c of entry.cloud.keys()) names.add(c);
    return [...new Set([...doc.order, ...Array.from(names).sort()])].filter(c => c !== globalCategory);
  }
  function candidate(pkg, src, order) {
    return entryCategory(src.get(pkg), order);
  }
  function entryCategory(e, order) {
    if (!e) return "";
    return order.find(c => e.cloud.get(c) === "active") || order.find(c => e.cloud.has(c)) || (e.legacy ? "game" : "");
  }
  function globalValue(key, cfg, cat, legacy) {
    switch (key) {
      case "WALL": return "熄屏 " + cfg.WALL_IDLE + " / 亮屏 " + cfg.WALL_SCREEN_ON + (Number(cfg.WALL_WIRELESS) ? " / 无线 " + cfg.WALL_WIRELESS : "");
      case "MODE": return cfg.CHARGE_MODE;
      case "BYPASS": return cat === "game" && cfg.BYPASS_AUTO_GAME === "1" && cfg.GAME_POLICY === "bypass" ? "prefer" : "none";
      case "ALLOW_PSEUDO": return legacy ? "1" : "0";
      case "KEEP_MIN": return "15";
      case "KEEP_LOCKED": case "NIGHT_EXCEPTION": return "0";
      default: return cfg[key];
    }
  }
  // Use a private temp file on the same filesystem, and check the loaded snapshot
  // before replacement. Only fixed module paths and encoded bytes enter the shell.
  async function saveRules(exec, encode, path, before, after) {
    const q = s => "'" + s.replace(/'/g, "'\\''") + "'";
    async function run(command) {
      const result = await exec(command);
      if (result.errno !== 0) throw Error(result.errno === 73 ? "文件已被其他编辑器修改，请重新读取后再保存" : result.stderr || String(result.errno));
      return result.stdout;
    }
    // Separate bridge calls avoid the shell's per-argument length limit on large lists.
    const prefix = path + ".stage.";
    const dir = (await run("umask 077; mktemp -d " + q(prefix + "XXXXXX"))).trim();
    if (!dir.startsWith(prefix) || !/^[a-zA-Z0-9]{6}$/.test(dir.slice(prefix.length))) throw Error("临时目录无效");
    const oldFile = q(dir + "/before"), newFile = q(dir + "/after"), target = q(path);
    try {
      for (const [file, text] of [[oldFile, before], [newFile, after]]) {
        const data = encode(text);
        for (let i = 0; i < Math.max(1, data.length); i += 32768) {
          await run("umask 077; printf '%s' " + q(data.slice(i, i + 32768)) + " | base64 -d " + (i ? ">> " : "> ") + file);
        }
      }
      // Use the stable parent directory inode for a short compare-and-replace lock.
      await run("(flock -x 0 <&9 || exit 1; if [ -e " + target + " ]; then [ -f " + target + " ] && cmp -s " + oldFile + " " + target + " || exit 73; " +
        "else [ ! -s " + oldFile + " ] || exit 73; fi; mv -f " + newFile + " " + target + ") 9<" + q(path.slice(0, path.lastIndexOf("/"))));
    } finally { await exec("rm -f " + oldFile + " " + newFile + "; rmdir " + q(dir)); }
  }
  function mount({moddir, exec, encode, parseConfig, onGlobal, onStatus, onStats, isOplus}) {
    const id = key => document.getElementById("ap-" + key);
    const panel = id("panel"), host = id("controls"), refresh = id("refresh"), statusNode = id("status");
    function el(tag, text, className, key) {
      const node = document.createElement(tag);
      if (text !== undefined) node.textContent = text;
      if (className) node.className = className;
      if (key) node.id = "ap-" + key;
      return node;
    }
    function icon(name) {
      const container = el("span", undefined, "icon-wrap");
      // Only literal icon names from the navigation definitions below.
      container.innerHTML = `<svg class="ico" aria-hidden="true" viewBox="0 0 24 24"><use href="#i-${name}"/></svg>`;
      return container;
    }
    function button(text, click, key, style = "ghost") {
      const node = el("button", text, "btn-" + style, key);
      node.type = "button"; node.onclick = click;
      return node;
    }
    function option(value, text) {
      const node = el("option", text); node.value = value; return node;
    }
    function label(key, text) {
      const node = el("label", text); node.htmlFor = "ap-" + key; return node;
    }
    const rulesPath = moddir + "/app-rules.conf";
    let cfg, src, doc, raw, installed, fresh, cats, loading, list, menu, filters, heading, actionStatus;
    let labels = new Map(), aliases = new Map(), labelsGeneration = 0, nameStatus = "";
    let page = "menu", detail, busy = false, ready = false, query = "", all = false, limit = 100;
    let stats = {state: "waiting"}, labelsPending;
    function report(next) {
      stats = next;
      if (onStats) onStats(stats);
    }
    function counts() {
      const groups = new Set();
      let active = 0, history = 0, matched = 0;
      for (const [pkg, item] of src) {
        let current = false;
        for (const [cat, flag] of item.cloud) {
          if (flag === "active") { groups.add(cat); current = true; }
        }
        if (current) { active++; if (installed?.has(pkg)) matched++; }
        else if (item.cloud.size) history++;
      }
      return {categories: groups.size, active, history, matched: installed ? matched : null,
              installed: installed?.size ?? null, labels: null, rules: doc.app.size};
    }
    let orderDraft = "", savePending, updateDetail, configRevision = 0;
    function status(text) {
      statusNode.textContent = text === "名单已读取" ? "" : text;
      if (actionStatus) actionStatus.textContent = text;
      if (onStatus) onStatus(text);
    }
    const before = () => doc[detail.scope].get(detail.name) || Object.create(null);
    const original = key => before()[key] || "";
    function dirty() {
      if (page === "groups") return orderDraft.trim().replace(/\s+/g, " ") !== doc.order.join(" ");
      return page === "detail" && (detail.isNew || detail.edits.size > 0 || detail.badInput.size > 0);
    }
    function transition(next) {
      if (busy) return false;
      if (!dirty()) return next(false);
      if (window.confirm("保存改动后继续？点击取消可选择放弃改动或留在当前页面。")) {
        return savePending().then(saved => saved && next(false));
      }
      if (window.confirm("放弃尚未保存的改动并继续？点击取消可留在当前页面。")) return next(true);
      return false;
    }
    function lock(value) {
      busy = value;
      refresh.disabled = busy;
      host.disabled = busy || !ready;
    }
    async function file(path, label, optional) {
      // A line-oriented bridge can otherwise lose the last line of an optional file.
      const q = "'" + path.replace(/'/g, "'\\''") + "'";
      const cat = "cat " + q;
      const read = optional ? "if [ -e " + q + " ] || [ -L " + q + " ]; then " + cat + "; else :; fi" : cat;
      const result = await exec(read + " && printf '.\\n'");
      if (result.errno !== 0) throw Error(label + "读取失败：" + (result.stderr || result.errno));
      const data = result.stdout.replace(/\r?\n$/, "");
      if (!data.endsWith(".")) throw Error(label + "读取不完整");
      return data.slice(0, -1);
    }
    const knownApps = () => new Set([...(installed || []), ...src.keys(), ...doc.app.keys()]);
    const catalog = "sh '" + moddir.replace(/'/g, "'\\''") + "/app-catalog.sh' ";
    // A completed shell read always ends with its own marker. Never promote a
    // truncated bridge response (or an empty pm error message) to a valid list.
    function records(res) {
      if (!res || res.errno !== 0 || typeof res.stdout !== "string") return null;
      const lines = res.stdout.trimEnd().split(/\r?\n/);
      return lines.pop() === "." ? lines : null;
    }
    const searchKey = s => s.normalize("NFKC").toLowerCase().replace(/[\s\u200b-\u200f\ufeff]+/g, "");
    async function readLabels(generation, refreshNames) {
      if (!installed || !installed.size) return;
      const found = new Map(), keys = new Map();
      let error = "bridge", system = 0, apk = 0;
      try {
        const res = await exec(catalog + (refreshNames ? "index refresh" : "index"));
        const index = records(res);
        if (!index) {
          error = ({10:"packages", 11:"reader", 12:"empty"})[res?.errno] || "bridge";
          throw Error(error);
        }
        const [tag, digest, size] = (index[0] || "").split("\t");
        if (tag !== "#index" || !/^[a-f0-9]{64}$/.test(digest) || !/^[1-9]\d{0,5}$/.test(size) || +size > 147457)
          throw Error("index");
        for (let start = 0; start < +size; start += 64) {
          if (generation !== labelsGeneration) return;
          const rows = records(await exec(catalog + "page " + digest + " " + start));
          if (!rows || rows.length !== Math.min(64, +size - start)) throw Error("page");
          for (const line of rows) {
            const [pkg, raw, extra] = line.split("\t");
            if (pkg === "#counts") {
              if (/^\d+$/.test(raw) && /^\d+$/.test(extra)) { system = +raw; apk = +extra; }
              continue;
            }
            const name = raw?.trim();
            if (extra != null || !installed.has(pkg) || !name || name.length > 160 || /[\x00-\x1f\x7f]/.test(name)) continue;
            if (!found.has(pkg)) found.set(pkg, name); // launcher before application
            if (!keys.has(pkg)) keys.set(pkg, new Set());
            keys.get(pkg).add(searchKey(name));
          }
        }
        error = found.size ? "" : "empty";
      } catch (_) { /* A truncated transfer is never a complete or cacheable list. */ }
      if (generation !== labelsGeneration) return;
      if (!error) {
        // Neither package names nor validated aliases can contain NUL. Join
        // them with that boundary so one substring search covers every name.
        for (const [pkg, names] of keys) keys.set(pkg, [pkg.toLowerCase(), ...names].join("\0"));
        labels = found; aliases = keys; sortedInstalled = null;
      }
      const why = {reader:"系统和离线读取器未正常完成", packages:"无法读取名称所需的名单",
        bridge:"名称传输失败或不完整", empty:"未获取到有效应用名称"};
      if (error) {
        nameStatus = why[error] + "。无法获取名称时可先搜包名，或点「重新读取」。";
        report({...stats, state:"labels_error", labels:null, labelError:error});
      } else {
        nameStatus = `已安装 ${installed.size} 个应用，已读取 ${labels.size} 个名称。` +
          (labels.size < installed.size ? "无法获取名称的条目可按包名搜索。" : "");
        report({...stats, state:"ready", labels:labels.size, systemLabels:system, apkLabels:apk});
      }
      if (page === "menu" || page === "apps") drawList();
      else if (page === "detail" && detail.scope === "app") heading.textContent = (labels.get(detail.name) || detail.name) + " · 应用规则";
    }
    function load(refreshNames = false) {
      if (loading) return loading;
      return Promise.resolve(transition(() => read(refreshNames)));
    }
    function ensureLoaded() {
      return loading || (ready ? Promise.resolve(true) : load());
    }
    function read(refreshNames) {
      lock(true); status("正在读取…"); report({state: "loading"});
      const generation = ++labelsGeneration, revision = configRevision;
      loading = Promise.resolve().then(async () => {
        try {
          const [text, cloud, games, conf, pm, marker] = await Promise.all([
            file(rulesPath, "应用规则", true), file(moddir + "/runtime/cloud-apps.tsv", "云端名单", true),
            file(moddir + "/games.list", "游戏名单", true), file(moddir + "/config.conf", "全局配置", false),
            exec(catalog + "packages"), exec("if [ -f '" + moddir.replace(/'/g, "'\\''") + "/runtime/fresh-app-defaults' ]; then echo fresh; fi")
          ]);
          if (marker.errno !== 0) throw Error("无法确认升级状态");
          doc = parseRules(text); src = sources(cloud, games); raw = text;
          if (revision === configRevision) cfg = parseConfig(conf);
          fresh = marker.stdout.trim() === "fresh";
          const packages = records(pm);
          installed = packages && new Set(packages.filter(s => s.startsWith("package:")).map(s => s.slice(8).trim()).filter(s => packageName.test(s)));
          if (!installed?.size) installed = null;
          sortedInstalled = null;
          labels = new Map(); aliases = new Map(); nameStatus = installed ? "已读取 " + installed.size + " 个已安装应用，正在读取名称；现在可先按包名搜索。" : "";
          if (!installed) all = true;
          ready = true; page = "menu"; detail = null;
          report({...counts(), state: installed ? "labels" : "packages_error"});
          render(); status(installed ? "名单已读取" : "读取已安装应用失败；已显示全部名单，可重试");
          labelsPending = readLabels(generation, refreshNames);
          return true;
        } catch (err) {
          report({state: "error"});
          ready = false; page = "menu"; detail = null; actionStatus = null;
          savePending = updateDetail = null; host.replaceChildren();
          status("无法加载，未修改任何文件。" + err.message);
          return false;
        } finally { lock(false); loading = null; }
      });
      return loading;
    }
    function go(next) {
      if (!ready) return false;
      return transition(() => {
        detail = null; page = next; status(""); render(true);
        return true;
      });
    }
    // Only the installed set has stable membership across manual rule edits.
    // Cache its order and search keys until names or packages change.
    let sortedInstalled;
    const comparePackages = (a, b) => (labels.get(a) || a).localeCompare(labels.get(b) || b) || a.localeCompare(b);
    const packageKey = pkg => aliases.get(pkg) || pkg.toLowerCase();
    // A missing UTF-16 code unit rules out a match. Low-bit collisions only
    // cause extra includes checks; the mask alone never accepts a result.
    function characterMask(s) {
      let mask = 0;
      for (let i = 0; i < s.length; i++) mask |= 1 << (s.charCodeAt(i) & 31);
      return mask;
    }
    function matchingPackages(q) {
      if (q.includes("\0")) return [];
      if (all) return [...knownApps()].filter(pkg => !q || packageKey(pkg).includes(q)).sort(comparePackages);
      if (!sortedInstalled) sortedInstalled = [...installed].sort(comparePackages).map(pkg => {
        const key = packageKey(pkg);
        return {pkg, key, mask: characterMask(key)};
      });
      const matches = [], required = characterMask(q);
      for (const {pkg, key, mask} of sortedInstalled) {
        if ((mask & required) !== required) continue;
        if (!q || key.includes(q)) matches.push(pkg);
      }
      return matches;
    }
    function drawList() {
      const q = searchKey(query), searching = q.length > 0;
      if (menu) menu.hidden = searching;
      id("info").hidden = page !== "menu" || searching;
      filters.hidden = page === "menu" && !searching;
      list.replaceChildren();
      if (filters.hidden) return;
      const matches = matchingPackages(q);
      if (nameStatus) list.append(el("p", nameStatus, "q-sub"));
      if (!matches.length && stats.state !== "labels_error") list.append(el("p", nameStatus.includes("正在读取名称") ? "暂未匹配，名称读完会自动更新结果。" : "没有匹配的应用。可试试包名，或切换名单范围。", "q-sub"));
      for (const pkg of matches.slice(0, limit)) {
        const row = el("div", undefined, "ap-row"), info = el("div");
        const rule = doc.app.get(pkg) || {}, entry = src.get(pkg), cat = rule.CATEGORY || entryCategory(entry, cats);
        const name = labels.get(pkg);
        info.append(el("strong", name || pkg));
        if (name) info.append(el("div", pkg, "q-sub"));
        const source = rule.CATEGORY ? "手动" : entry?.cloud.get(cat) === "active" ? "本机云控" : entry?.cloud.has(cat) ? "历史分类" : "";
        const badges = [cat && cat !== globalCategory ? (source ? source + " · " : "") + catLabel(cat) : "仅跟随全局"];
        if (entry?.legacy) badges.push("来自旧游戏名单");
        if (all && installed && !installed.has(pkg)) badges.push("未安装");
        if (rule.DELETED === "1") badges.push("手动已删除");
        for (const [c, flag] of entry?.cloud || []) if (flag === "removed") badges.push("云端已移除 · " + catLabel(c));
        info.append(el("div", badges.join(" · "), "q-sub"));
        const edit = button("编辑", () => open("app", pkg));
        edit.setAttribute("aria-label", "编辑 " + (name || pkg));
        row.append(info, edit); list.append(row);
      }
      if (matches.length > limit) list.append(button("显示更多（共 " + matches.length + " 项）", () => {limit += 100; drawList();}));
    }
    function manual(scope) {
      const app = scope === "app", key = app ? "add-app" : "add-category";
      const line = el("div", undefined, "add-row"), input = el("input", undefined, undefined, key);
      input.type = "text"; input.placeholder = app ? "例如 com.example.reader" : "例如 navigation";
      input.setAttribute("autocapitalize", "none"); input.spellcheck = false;
      const submit = () => open(scope, input.value.trim(), app);
      input.onkeydown = e => { if (e.key === "Enter") { e.preventDefault(); submit(); } };
      line.append(input, button(app ? "添加" : "打开", submit, key + "-open", "secondary"));
      host.append(label(key, app ? "手动添加应用（填写包名）" : "新建或打开自定义分类"), line);
    }
    function appDirectory() {
      const search = el("input", undefined, undefined, "search");
      search.type = "search"; search.setAttribute("inputmode", "search"); search.value = query; search.placeholder = "搜索应用名或包名";
      search.oninput = () => { query = search.value; limit = 100; drawList(); };
      const searchBox = el("label", undefined, "ap-search");
      search.setAttribute("aria-label", "搜索应用名或包名");
      searchBox.append(icon("search"), search);
      host.append(searchBox);
      if (page === "menu") {
        menu = el("section", undefined, "ap-menu");
        const entries = [
          ["global", "全局默认", "充电模式、温控、旁路与游戏策略", () => onGlobal ? onGlobal() : status("请在全局设置中修改默认参数。")],
          ["groups", "分类模板", "按游戏、阅读等场景统一设置", () => go("groups")],
          ["apps", "应用规则", "给单个应用单独设置参数", () => go("apps")]
        ];
        for (const [key, title, desc, action] of entries) {
          const entry = button(undefined, action, key);
          entry.className = "ap-menu-item";
          const tile = el("span", undefined, "tile"), copy = el("span");
          tile.append(icon(({global: "controls", groups: "layers", apps: "grid"})[key]));
          copy.append(el("strong", title), el("small", desc));
          entry.append(tile, copy, icon("arrow"));
          const row = el("p"); row.append(entry); menu.append(row);
        }
        host.append(menu);
      }
      filters = el("section", undefined, "ap-filters");
      const allBox = el("input", undefined, undefined, "all"); allBox.type = "checkbox"; allBox.checked = all; allBox.disabled = !installed;
      const allLabel = el("label"); allLabel.append(allBox, el("span", " 显示全部名单（含未安装）"));
      allBox.onchange = () => {all = allBox.checked; limit = 100; drawList();};
      list = el("div", undefined, undefined, "list"); list.setAttribute("aria-label", "应用名单");
      filters.append(allLabel, list); host.append(filters);
      if (page === "apps") manual("app");
      drawList();
    }
    function groupDirectory() {
      const groups = el("section", undefined, "ap-groups");
      host.append(groups);
      for (const cat of cats) {
        const row = el("div", undefined, "ap-row"), count = Object.keys(doc.category.get(cat) || {}).length;
        row.append(el("strong", catLabel(cat)), el("span", count ? count + " 项覆盖" : "继承全局", "q-sub"),
          button("编辑模板", () => open("category", cat), "group-" + cat));
        groups.append(row);
      }
      manual("category");
      const order = el("input", undefined, undefined, "order"); order.type = "text"; order.value = orderDraft;
      savePending = async () => {
        const values = orderDraft.trim().split(/\s+/);
        if (values.includes(globalCategory)) { status("“仅跟随全局”不参与分类优先级。"); return false; }
        return persist("order", "", values);
      };
      const save = button("保存优先级", savePending, "order-save", "primary");
      order.oninput = () => {orderDraft = order.value; save.disabled = !dirty();}; save.disabled = !dirty();
      host.append(el("h3", "分类优先级"), label("order", "命中多个分类时取最前者，未列出的分类按名称排序（以空格分隔）"), order,
        el("p", "当前完整顺序：" + cats.map(catLabel).join(" → "), "q-sub", "effective-order"), save);
      actionStatus = el("p", undefined, "q-sub"); host.append(actionStatus);
    }
    function open(scope, name, manualAdd = false) {
      if (!ready || busy) return false;
      if (!validName(scope, name) || (scope === "category" && name === globalCategory)) {
        status(scope === "app" ? "请输入有效的应用包名" : "分类标识须以小写字母开头、最多 31 位，且不能是 global");
        return false;
      }
      if (page === "detail" && detail.scope === scope && detail.name === name) return true;
      return transition(() => {
        detail = {scope, name, parent: scope === "category" ? "groups" : page === "apps" ? "apps" : "menu",
          isNew: manualAdd && !knownApps().has(name), edits: new Map(), badInput: new Set()};
        page = "detail"; status(""); render(true);
        return true;
      });
    }
    const value = key => detail.edits.get(key) ?? original(key);
    function edit(key, next) {
      if (next === original(key)) detail.edits.delete(key);
      else detail.edits.set(key, next);
    }
    const fmt = (key, value) => {
      if (!value) return "未设置";
      return typeof fields[key][1][0] === "number" ? value : (words[value] || value);
    };
    const currentKey = key => key === "CC_MA" || key.startsWith("MAX_MA_");
    function preview(key, cat, app, editable) {
      const limit = +cfg.HARD_CUTOFF_TEMP || 470;
      const min = Math.min(+cfg.MIN_SAFE_MA || 1000, +cfg.MAX_MA_WIRED || 12000);
      const entry = src.get(detail.name);
      let v = globalValue(key, cfg, cat, !fresh && !!entry?.legacy), origin = "全局 / 默认", issue = "";
      if (!app && key === "ALLOW_PSEUDO" && !fresh) v = "旧游戏名单中的应用开启，其他应用关闭";
      function layer(raw, source) {
        if (!raw) return;
        if (!valid(detail.scope, key, raw)) { issue = source + "值无效"; return; }
        if (currentKey(key) && +raw < min) { issue = source + "值低于安全下限，已忽略"; return; }
        if (key === "WALL" && +raw >= limit) {
          v = String(limit - 1); issue = source + "值受硬红线限制";
        } else { v = raw; issue = ""; }
        origin = source;
      }
      if (app && editable) layer(doc.category.get(cat)?.[key], "分类模板");
      if (editable) layer(value(key), app ? "应用覆盖" : "分类模板");
      return {v, message: origin + "：" + fmt(key, v) + (issue ? "（" + issue + "）" : "")};
    }
    function detailPage() {
      const {scope, name} = detail, app = scope === "app", entry = src.get(name);
      const auto = app ? entryCategory(entry, cats) : name;
      const rows = new Map();
      let category, remove;
      const origin = el("p", undefined, "q-sub", "origin");
      const fieldsHost = el("section", undefined, undefined, "fields");
      const changes = el("p", undefined, "q-sub", "changes"); changes.setAttribute("aria-live", "polite");
      const save = button("保存策略", saveDetail, "save", "primary");
      const undo = button("放弃改动", () => {detail.edits.clear(); detail.badInput.clear(); render(true);}, "undo");
      const reset = button("恢复全部继承", () => {
        for (const key of rows.keys()) edit(key, "");
        detail.badInput.clear(); update();
      }, "reset");
      if (app) {
        const cloud = Array.from(entry?.cloud || [], ([c, f]) => catLabel(c) + (f === "removed" ? "（历史分类，当前无匹配时沿用）" : ""));
        host.append(el("p", [name, entry?.legacy && "来自旧游戏名单", ...cloud, !entry && "无云控分类"].filter(Boolean).join(" · "), "q-sub"));
        category = el("select", undefined, undefined, "value-CATEGORY");
        category.append(option("", "跟随本机云控分类（默认）"), option(globalCategory, "仅跟随全局"),
          ...cats.map(c => option(c, catLabel(c) + "模板")));
        category.value = value("CATEGORY");
        category.onchange = () => {edit("CATEGORY", category.value); update();};
        host.append(label("value-CATEGORY", "继承来源"), category);
        remove = button("删除应用规则", () => {
          if (value("DELETED") !== "1" && !window.confirm("保存删除后，即使重新导入也不会启用此应用。继续？")) return;
          edit("DELETED", value("DELETED") === "1" ? "0" : "1"); update();
        }, "delete");
      }
      host.append(origin, el("h3", "可调整的规则"), fieldsHost);
      const native = isOplus?.();
      if (native) fieldsHost.append(el("p", "一加：固定电流目标按 SuperVOOC 档位执行，始终遵守温墙。旁路使用原厂 PLC，不使用伪旁路。", "q-sub"));
      for (const [key, [title, range]] of Object.entries(fields)) {
        if (native && ["CC_BYPASS_THERMAL_WALL","ALLOW_PSEUDO","MAX_MA_WIRELESS"].includes(key)) continue;
        if (!applicable(scope, key)) continue;
        const row = el("div", undefined, "ap-field"), short = "value-" + key, numeric = typeof range[0] === "number";
        const input = el(numeric ? "input" : "select", undefined, undefined, short);
        if (numeric) {input.type = "number"; input.min = range[0]; input.max = range[1]; input.step = "1";}
        else input.append(...range.map(v => option(v, words[v])));
        const hint = el("span", undefined, "q-sub", "from-" + key);
        input.setAttribute("aria-describedby", "ap-from-" + key);
        const inherit = button("恢复继承", () => {detail.badInput.delete(key); edit(key, ""); update();}, "inherit-" + key);
        input.oninput = () => {
          if (input.validity?.badInput) detail.badInput.add(key);
          else { detail.badInput.delete(key); edit(key, input.value.trim()); }
          update(key);
        };
        row.append(label(short, title), input, hint, inherit); fieldsHost.append(row);
        rows.set(key, {input, hint, inherit, numeric});
      }
      const protection = el("section", undefined, "ap-protect");
      const soc = el("p"), night = el("p"), cutoff = el("p");
      protection.append(el("h3", "全局保护"), el("p", "以下设置仅在全局默认中修改。", "q-sub"), soc, night, cutoff);
      actionStatus = el("p", undefined, "q-sub");
      host.append(reset, protection);
      if (remove) host.append(remove);
      const footer = el("div", undefined, "ap-actions");
      footer.append(undo, save);
      host.append(changes, actionStatus, footer);
      function update(active) {
        const selected = app ? value("CATEGORY") || auto : name, cat = selected === globalCategory ? "" : selected;
        const deleted = app && value("DELETED") === "1";
        origin.textContent = (app ? "继承：" + (cat ? catLabel(cat) + "模板" : "仅跟随全局") +
          "；自动匹配：" + (catLabel(auto) || "无分类") : "继承来源：全局默认") +
          (deleted ? "。此应用标记为删除，不参与匹配；下方显示已保留的规则。" : "。未覆盖的参数随继承来源更新，电量保护始终优先。");
        for (const [key, {input, hint, inherit, numeric}] of rows) {
          const effective = preview(key, cat, app, true);
          // Keep the active input untouched so typing, blanking and invalid input
          // don't move the cursor or overwrite the user's draft.
          if (key !== active && !detail.badInput.has(key)) {
            input.value = value(key) || (!numeric || /^\d+$/.test(effective.v) ? effective.v || "" : "");
          }
          if (numeric) input.placeholder = "继承：" + fmt(key, effective.v);
          hint.textContent = detail.badInput.has(key) ? "请输入有效数值" : effective.message;
          inherit.hidden = !value(key) && !detail.badInput.has(key);
          inherit.disabled = input.disabled = deleted;
        }
        if (category) category.disabled = deleted;
        if (remove) remove.textContent = deleted ? "恢复应用规则" : "删除应用规则";
        reset.disabled = deleted || ![...rows.keys()].some(k => value(k) || detail.badInput.has(k));
        soc.textContent = "电量保护：" + (cfg.SOC_LIMIT_ENABLE === "1" ? `${cfg.SOC_MIN}%–${cfg.SOC_MAX}%` : "关闭");
        night.textContent = "夜间限流：" + (cfg.NIGHT_ENABLE === "1" ? `${cfg.NIGHT_START}–${cfg.NIGHT_END} · ${cfg.NIGHT_MAX_MA} mA` : "关闭");
        cutoff.textContent = "电池硬红线：" + (Number(cfg.HARD_CUTOFF_TEMP || 470) / 10) + " °C";
        const pending = dirty(); save.disabled = !pending; undo.disabled = !pending;
        changes.textContent = pending ? "有未保存的改动" : "";
      }
      async function saveDetail() {
        const patchValues = Object.fromEntries(detail.edits);
        if (detail.isNew && !own(patchValues, "DELETED")) patchValues.DELETED = "0";
        const invalid = [...detail.badInput][0] || Object.keys(patchValues).find(key => {
          const v = patchValues[key];
          return v && (!valid(scope, key, v) || (key === "WALL" && +v >= (+cfg.HARD_CUTOFF_TEMP || 470)) ||
            (currentKey(key) && +v < Math.min(+cfg.MIN_SAFE_MA || 1000, +cfg.MAX_MA_WIRED || 12000)));
        });
        if (invalid) {
          status("无法保存，请检查：" + (fields[invalid]?.[0] || "继承来源") + "。温墙须低于硬红线，电流不得低于全局安全下限。");
          (rows.get(invalid)?.input || category)?.focus();
          return false;
        }
        return dirty() ? persist(scope, name, patchValues) : true;
      }
      savePending = saveDetail;
      updateDetail = () => update([...rows].find(([, row]) => row.input === document.activeElement)?.[0]);
      update();
    }
    function render(focus = false) {
      cats = categories(doc, src); menu = null; actionStatus = null;
      savePending = updateDetail = null;
      host.replaceChildren();
      if (page !== "menu") host.append(button(page !== "detail" ? "‹ 策略" :
        detail.parent === "groups" ? "‹ 分类模板" : detail.parent === "apps" ? "‹ 应用规则" : "‹ 策略", () => go(page === "detail" ? detail.parent : "menu"), "back"));
      const title = page === "detail" ? detail.scope === "category" ? catLabel(detail.name) + " · 分类模板" :
        (labels.get(detail.name) || detail.name) + " · 应用规则" : {menu: "策略", groups: "分类模板", apps: "应用规则"}[page];
      heading = el("h2", title, undefined, "title"); heading.tabIndex = -1;
      heading.hidden = page === "menu";
      id("info").hidden = page !== "menu";
      host.append(heading);
      if (page === "detail") detailPage();
      else if (page === "groups") {orderDraft = doc.order.join(" "); groupDirectory();}
      else appDirectory();
      if (focus) {
        heading.focus({preventScroll: true});
        window.scrollTo?.(0, 0);
      }
    }
    async function persist(scope, name, changes) {
      if (!ready || busy) return false;
      lock(true);
      try {
        const next = patch(raw, scope, name, changes), parsed = parseRules(next);
        await saveRules(exec, encode, rulesPath, raw, next);
        doc = parsed; raw = next;
        report({...stats, rules: doc.app.size});
        if (detail) {detail.edits.clear(); detail.badInput.clear(); detail.isNew = false;}
        render(); status("策略已保存");
        return true;
      } catch (err) { status("保存失败：" + err.message); return false; }
      finally { lock(false); }
    }
    host.replaceChildren();
    panel.addEventListener("toggle", () => {if (panel.open) void ensureLoaded();});
    refresh.onclick = () => load(true);
    return {
      load,
      ensureLoaded,
      displayName(pkg) { return labels.get(pkg) || pkg; },
      waitForLabels: () => stats.state === "labels" ? labelsPending : Promise.resolve(),
      updateConfig(next) {
        ++configRevision;
        cfg = {...next};
        updateDetail?.();
      },
      async leave() {
        return transition(discard => {
          if (discard) {
            if (detail?.isNew) {page = detail.parent; detail = null;}
            else if (detail) {detail.edits.clear(); detail.badInput.clear();}
            render(); status("");
          }
          return true;
        });
      },
      async openApp(pkg) {
        if (!validName("app", pkg)) return false;
        if ((loading || !ready) && !(await ensureLoaded())) return false;
        return open("app", pkg);
      }
    };
  }
  window.ChargePilotProfiles = {mount, parseRules, patch, sources, categories, candidate, saveRules};
})();
