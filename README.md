# ChargePilot-tide

> [!IMPORTANT]
> **账号迁移说明**
>
> 我的原 GitHub 账号是 [@luoyi0914](https://github.com/luoyi0914)。由于丢失了双重验证（2FA）验证码，我目前无法登录原账号。现在使用的新账号是 [@luoyu0914](https://github.com/luoyu0914)，之前的其他项目也会陆续迁移到这里。

开发工具：[cccodroid](https://github.com/greyoak111/cccodroid)。

Android Root 充电管理模块，支持 KernelSU、APatch 和 Magisk。通过默认离线的 WebUI 查看电池侧功率，按全局、云控分类或单个应用设置充电策略。限流、停充和真旁路是否可用，取决于本地配置和设备实际暴露的接口。

**[下载 v1.3.0 正式版](https://github.com/luoyu0914/ChargePilot-tide/releases/download/v1.3.0/ChargePilot-tide_v1.3.0.zip) · [所有版本](https://github.com/luoyu0914/ChargePilot-tide/releases) · [用户使用教程](docs/USER_GUIDE.md) · [离线教程 HTML](docs/USER_GUIDE.html) · [更新日志](CHANGELOG.md) · [反馈问题](https://github.com/luoyu0914/ChargePilot-tide/issues)**

> **升级前请注意**：此前只靠自动探测控制充电的设备，升级后将进入仅观察模式。请在「诊断 → 设备适配中心」核对本机状态，或查看[机型适配库](https://tide.luoyi0914.cn/)。

## WebUI 界面预览

| 概览 | 策略 | 全局默认 | 诊断 |
| :---: | :---: | :---: | :---: |
| [![概览：电量、净功率和趋势](docs/screenshots/overview.png)](docs/screenshots/overview.png) | [![策略：应用搜索和分类模板](docs/screenshots/policies.png)](docs/screenshots/policies.png) | [![全局默认：温控、电流与游戏旁路](docs/screenshots/settings.png)](docs/screenshots/settings.png) | [![诊断：版本核对和设备能力](docs/screenshots/diagnostics.png)](docs/screenshots/diagnostics.png) |

界面跟随系统深浅色，点击截图可查看大图。以上为 **v1.1.0** 离线 WebUI 使用示例数据渲染的截图，不代表特定设备的实测表现。

- **想临时改一次充电？** 在「概览 → 临时调整」操作，不改长期配置。
- **切出游戏回复消息？** 在「策略 → 全局默认 → 游戏策略」开启「切出游戏后保持旁路」，滑动或输入 1–300 秒（默认 15 秒）。只延续已开启的有线游戏旁路，不会把限流变成真旁路。
- **想知道为什么充得慢？** 在「诊断 → 本次充电诊断」对照请求上限、节点回读和电池实测。

模块作者：**玖清雨「软件cccodroid+gpt-6.3-astra」** · 许可证：[GPL-3.0](LICENSE)。此项目基于 [ChargePilot](https://github.com/luoyi0914/ChargePilot)，保留原项目历史和贡献者署名。

> 从原版迁移：请从本仓库 Releases 手动下载 `ChargePilot-tide_v*.zip` 并覆盖安装一次。为保留原有配置，模块 ID 仍是 `charge_pilot`，两者不能并排安装。安装 tide 版后，更新地址指向本仓库。新机型建议先启用 Dry-Run 观察。

---

## 分应用配置

从 WebUI 的 **策略 → 分类模板 / 应用规则** 开始。分类和单个应用都只保存改过的字段：例如导航分类设为 3 A，《某导航》只设温墙；日后修改分类电流，该应用会自动跟随。清空某项覆盖即可恢复继承。

- 策略页按当前 Android 用户的已安装名单搜索，没建过规则也可查找。首次打开会在本机优先读取 Android 系统的桌面入口名称和应用名称；缺失时回退到离线 APK 解析。包名可立即搜索。未解析到名称的应用显示包名；换机、首次升级后可能需要稍等。名称缓存仅在本机，不创建或修改充电规则。
- 首次启动只读导入已识别的小米显示云控名单，随后每 6 小时检查一次；不支持的系统仍可手动添加。默认只看已安装应用，云控已移除的历史条目有标记，不会覆盖手动分类或复活已删除的条目。
- 应用默认按本机当前云控分类继承模板；命中多个当前分类时按用户设定的优先级选一套。没有当前分类才沿用历史云控分类，再回退到旧游戏名单或全局。显式指定分类和「仅跟随全局」仍优先。显示场景不是原厂充电温控规则。新装模块默认不申请伪旁路；自旧版升级时保留旧游戏名单的兼容行为。
- 锁屏默认回到全局息屏策略。开启保留后，根据与前台应用同一 Android 用户的明确后台定位服务证据延长，否则从上次确认起默认 15 分钟超时。不能仅从进程存活断定导航仍在运行。
- 夜间例外只允许单个应用显式开启。调高应用或分类的请求上限不等于提高实际电流，不修改厂商热保护。硬红线、SOC 保护和手动停充仍在全局仲裁。
- 诊断中的 `fg_pkg` 是观测前台，`profile_pkg`、`profile_category` 和 `profile_retained` 才是命中的应用、分类和锁屏保留状态。

## 核心特性

1. **预测式双温墙温控（有线 + 无线）**
   - 独立区分 **息屏温墙**（默认 `43.0°C`）、**亮屏温墙**（默认 `40.0°C`）与可选 **无线自定义温墙**。
   - 用最近 60 秒的温度趋势预测升温，默认前瞻 90 秒。日常限流综合实温与预测值；降温后按温度余量分档回升，短时反弹暂停加流。硬高温保护只看实温。
   - **硬安全红线**：`47.0°C`（可调）最高优先级硬切保护 + 硬件 JEITA/芯片级保护底线。

2. **直接恒流模式 (`cc`)**
   - 支持在 WebUI 使用滑动条或精确输入设置目标电流。
   - 提供独立开关 `CC_BYPASS_THERMAL_WALL`：默认 `0`（日常温墙仍兜底限流）；开启 `1` 时跳过日常温墙直冲目标电流，但 `HARD_CUTOFF_TEMP` 硬红线始终生效。

3. **有线旁路与游戏限流**
   - 支持 **手动开关**、**前台游戏名单 (`games.list`) 自动触发** 以及 **电量上限旁路维持**（仅在具备真旁路能力时）。
   - 提供 **低电量保底开关 (`BYPASS_LOW_SOC_GUARD`)** 与阈值（默认 `20%`，带 `+2%` 回差防抖），低电先缓充保底，电量达标后再切入旁路。
   - 严格区分 **真旁路 (`TRUE_BYPASS`)**、**厂商/伪旁路 (`PSEUDO_BYPASS`)** 与 **输入挂起 (`INPUT_SUSPEND`)**，绝不把 `input_suspend` 冒充为旁路直供。

4. **电量区间保护 & 跨午夜夜间慢充**
   - `SOC_MAX` / `SOC_MIN` 迟滞停充与最小保持时长 `SOC_MIN_HOLD_SEC`，优先使用有线真旁路，不支持或无线充电时自动回退停充迟滞。
   - 首页「充电模式快捷切换」中，同一个按钮可停止或开始充电，不改动已设上下限。例如设置 70%～80% 后，可在 75% 提前停充或恢复；到上限仍自动停充，到下限仍按保护设置自动恢复。如果在上限停充后点击「开始充电」，本次可继续充过上限；回到上限以下后，下次到上限仍会停充。下限自动恢复后也可手动停充。未开启区间保护时，手动停充保持到再次点击或拔线。仅在设备支持停充且未启用试运行时可用，高温硬保护始终优先。
   - 支持跨午夜时段（如 `23:00` → `07:00`）自动将充电上限封顶至 `NIGHT_MAX_MA`。

5. **精准亮息屏与前台场景识别**
   - 背光归零快路径零开销判定息屏；亮屏或 OLED AOD 场景通过 `dumpsys power` 精确区分 `Awake` 与 `Dozing`。
   - 前台游戏识别使用轻量 `dumpsys window displays`，所有子进程执行均带 2.5 秒硬超时与自动回收。

6. **默认离线 KSU WebUI：概览 / 策略 / 诊断**
   - 无需外网 CDN、不常驻 HTTP 服务，通过 `ksu.exec` 读写配置、原子落盘热生效。
   - 概览的温度、温墙、电流与带正负号的功率趋势使用守护进程采样；功率为电池侧电压 × 电流，充入为正、放出为负，不代表整机功耗。旧版历史没有功率数据，不补算。
   - 概览可一次提交多项临时调整，仅覆盖选中的策略字段，不写配置。守护进程观测外部电源断开满 10 秒才清除，短时重连可保留。手动停充、热保护和 SOC 保持不会被当成断电；保护仍优先，试运行不接受临时指令。
   - 诊断分开显示用户、适配和当前请求上限、写入前节点回读与电池实测，另有旁路命令结果、温控步进、策略事件和版本核对。
   - 显示云控、安装及名称统计。诊断快照附近期采样和策略记录，默认不导出前台与匹配包名或应用名单。详见使用教程。

---

## 仲裁优先级架构

```mermaid
flowchart TD
    S["传感器与场景采集<br/>(温度/电流/电量/亮息屏/前台包名)"] --> P0
    P0{"P0: 温度 ≥ HARD_CUTOFF?"} -->|是| A0["硬红线停充 / 最低安全电流"]
    P0 -->|否| P1
    P1{"P1: SOC 区间保护激活?"} -->|是| A1["有线真旁路维持 / 否则迟滞停充"]
    P1 -->|否| P2
    P2{"P2: 有线手动或游戏旁路请求?"} -->|是| A2["低电保底缓充 或 旁路直供"]
    P2 -->|否| P3
    P3{"P3: 命中夜间慢充时段?"} -->|是| A3["封顶至 NIGHT_MAX_MA"]
    P3 -->|否| P4
    P4{"P4: CHARGE_MODE"} -->|thermal| A4["预测式双温墙动态步进"]
    P4 -->|cc| A5["直接恒流 (可选温墙兜底)"]
```

---

## 设备适配中心（v1.2.0）

诊断 → 设备适配中心可查看本机品牌、型号、设备代号、平台、Android 版本、内核和控制状态。默认离线。仅点击「查询机型库」时，调用系统 HTTPS 客户端向 [机型库](https://tide.luoyi0914.cn/) 发送设备代号；不发送报告、应用、配置、日志或历史。服务端能看到网络来源。没有系统 curl 或查询失败时可在浏览器手动查。按代号最多显示 10 条，逐条核对型号、系统和内核。L0 未收录、L1 已识别、L2 部分验证、L3 完整验证；完整验证也不代表所有功能可用。在线记录不能更改本机权限。

「保存适配报告」只写入本机下载目录。仅观察模式下可按实际情况手动记录未插电、有线和无线样本，保留各场景最近一次。切换页面进程或身份改变会清空样本。先检查预览，再在浏览器打开 https://tide.luoyi0914.cn/submit.html 选文件并确认；收件服务暂不可用时请先保存在本机。v1.2.0 以 `tide.compat/3` 报告额外列出小米系、Oplus 系、vivo/iQOO、三星、Google、华为/荣耀的固定候选项（仅在存在时读取）。未匹配品牌仍使用通用只读采集。厂商名称用于选择读取清单，不代表已验证兼容。报告包含可选的电源接口原始读数和权限位，不证明单位、写入效果或真旁路。它不同于诊断快照，不含运行日志、应用名单、当前前台、手动覆写路径或序列号。

## 一加 PJX110 实验性原生控制（v1.3.0）

[一加实测与使用说明](docs/PJX110.md) · 完整匹配 OnePlus / PJX110 / OP5D06L1 / pineapple / Android 15 / 6.1.118 时显示专属面板，默认只读。仅在识别为 `PJX110_15.0.0.860(CN01)`（驱动参考版）或 `PJX110_15.0.0.861(CN01)`（实机只读反馈，额外核对两次原始设置）且本机检查通过时，可在概览的「一加 · 原生控制」一次启用自动策略。再次插线或重启时，按本机偏好重新检测，不重放手动停充。只有 PLC 旁路额外要求内核提供可核实的状态枚举。没有运行脚本、切换开关或提交报告的日常前置要求。有线稳定充入后自动比较电量计变化和电流原值积分，区分即时估算、区间平均与原始读数。不再用同源的 Android 电流接口确认单位；不把估算填入正式电流、功率、历史或策略。正常插线后自动观察 PLC 变化、快充及原生设置。诊断页折叠保留开发者手动对照，不依据回读认定供电路径。

型号或设备代号命中这一范围时先锁定只读，不继承旧换算、手动覆写、其他 Profile 或自动探测到的控制能力。一加与小米共用首页、全局、应用、游戏、夜间和临时调整。策略按 mA 计算，一加执行层在 SuperVOOC 下请求原厂档位（名义下限 1500 mA，2000 mA 对应 22 W 档），并独立使用 MMI、SOC 和 PLC 接口，遵循原厂温控、电池保护、系统投票及恢复租约；不提供精确 mA 限流，不把 PLC 回读称为真旁路。当前真实硬件尚未验证，实验授权不等于机型库验证。其他机型沿用下述优先级。

## 多机型 HAL 适配优先级

1. **手动节点覆写**：WebUI「诊断 → 手动节点覆写」中开启 `HAL_OVERRIDE_ENABLE` 并填入自定义 sysfs 路径与单位。
2. **机型配置文件**：自动匹配 `module/profiles/<ro.product.device>.conf`（当前内置 `warsaw.conf` 作为小米 HyperOS MCA 基准，并附 `example.conf` 模板）；内置 `warsaw` 还需匹配 `M332BF` 型号。部分配置只允许其明确声明的接口。
3. **运行时自动探测**：依次探测 `auto:xiaomi_mca` → `auto:generic_psy`（不再把含义不明确的 `charge_control_limit` 当作电流，并通过写权限位过滤 `0444` 只读节点）。
4. **安全降级**：无可用的本地配置或手动覆写时强制仅观察，即使节点可写、在线有记录、旧配置中 `DRY_RUN=0` 也不写。此前仅靠自动探测控流的设备升级后会停止控制。已有明确手动覆写仍有优先权，升级前请核验。

欢迎提交你的机型配置文件，详见 [机型适配与贡献指南](docs/DEVICE_PROFILE_GUIDE.md)。

---

## 安装与使用

### 1. 下载与刷入
1. 前往 [Releases](https://github.com/luoyu0914/ChargePilot-tide/releases) 下载最新 `ChargePilot-tide_v*.zip`。
2. 在 **KernelSU / APatch / Magisk** 管理器中刷入模块并重启手机。
3. 覆盖升级会自动保留 `/data/adb/modules/charge_pilot/config.conf` 与 `games.list`。
4. 已接入 `updateJson`，可在管理器内直接检测后续在线更新。

### 2. 打开 WebUI
- **KernelSU / APatch**：在模块列表中直接点击 ChargePilot-tide 的 **WebUI** 按钮。
- **Magisk**：可使用兼容 KSU WebUI 的管理器（如 KsuWebUIStandalone）打开模块界面，或直接编辑 `/data/adb/modules/charge_pilot/config.conf`（守护进程会在下一个轮询周期自动热重载）。

### 控制中心：一键开始 / 停止充电
在支持 **Root Shell 命令**的第三方快捷磁贴或自动化工具中，新建磁贴并设置以下命令（需要为该工具授予 Root 权限）。模块不会自动添加系统磁贴。

```sh
sh /data/adb/modules/charge_pilot/charge-control.sh toggle
```

`toggle` 读取守护进程状态，按和首页按钮相同的规则提交开始或停止请求；也可指定 `start` 或 `stop`，重复执行不会反向切换。`status` 只输出当前可执行的动作。状态过期、未插电、试运行或硬保护时不会提交命令。

### 3. 首次试用建议
- 首次在新机型上运行，建议先在「策略 → 全局默认」开启并保存 **仅观察模式**，进入「诊断」页核对探测到的控制节点与能力表，只有本机已单独核验的配置才考虑关闭 Dry-Run。
- 也可先下载 Release 中的只读探测脚本 `probe_device.sh` 在 Root Shell 中运行：
  ```sh
  sh probe_device.sh
  ```
  该脚本**严格只读**，不会写入任何 `/sys` 节点。

---

## 常用配置项 (`config.conf`)

| 配置键 | 默认值 | 说明 |
|---|---|---|
| `DRY_RUN` | `0` | `1` 为仅观测不写硬件节点；切入 `1` 时立即恢复原厂默认 |
| `CHARGE_MODE` | `thermal` | `thermal`（预测双温墙）或 `cc`（直接恒流） |
| `WALL_IDLE` / `WALL_SCREEN_ON` | `430` / `400` | 息屏 / 亮屏目标温墙（0.1°C 单位，即 `43.0°C` / `40.0°C`） |
| `WALL_WIRELESS` | `0` | 无线自定义温墙；`0` 表示跟随亮息屏温墙 |
| `BAND` | `10` | 温控死区半宽（`3` ~ `50`，即 `±0.3°C` ~ `±5.0°C`） |
| `PRED_HORIZON_S` | `90` | 前瞻 15–300 秒；超过 90 秒逐渐降低预测权重，升级保留原值 |
| `HARD_CUTOFF_TEMP` | `470` | 最高优先级硬红线（`47.0°C`） |
| `MAX_MA_WIRED` / `MAX_MA_SCREEN_ON` / `MAX_MA_WIRELESS` | `12000` / `6000` / `5000` | 有线息屏 / 有线亮屏 / 无线最大目标电流（mA） |
| `CC_MA` / `CC_BYPASS_THERMAL_WALL` | `6000` / `0` | 恒流目标电流 / 是否跳过日常温墙（硬红线仍有效） |
| `BYPASS_MANUAL` / `BYPASS_AUTO_GAME` | `0` / `1` | 手动旁路 / 前台游戏自动旁路 |
| `GAME_BYPASS_GRACE` | `0` | 开启后，亮屏切出游戏时延续已开启的有线游戏旁路，切回取消计时。不会把只限流升级成旁路。 |
| `GAME_BYPASS_GRACE_SEC` | `15` | 旁路保持时长，1–300 秒。从检测到游戏切出开始，切换其他应用不续时。 |
| `UNPLUG_POLL_SEC` | `15` | 未插电时检查电源的间隔。默认持续未插电时约每 45 秒更新电池读数，接电即恢复正常采样。 |
| `GAME_POLICY` / `GAME_MAX_MA` | `bypass` / `2000` | 游戏策略：沿用旁路，或 `current` 仅限制有线电流；游戏上限不会抬高已有温控或夜间限制 |
| `BYPASS_TEMP_ENABLE` / `BYPASS_TEMP_ON` / `BYPASS_TEMP_OFF` | `0` / `420` / `390` | 温度真旁路（默认关闭）：有线且设备支持真旁路时，42°C 进入，39°C 退出；保留低电和高温保护 |
| `BYPASS_LOW_SOC_GUARD` / `BYPASS_MIN_SOC` | `1` / `20` | 低电保底开关与最低允许旁路电量（带 `+2%` 回差） |
| `SOC_LIMIT_ENABLE` / `SOC_MAX` / `SOC_MIN` | `0` / `80` / `70` | 电量区间保护开关与上下限 |
| `NIGHT_ENABLE` / `NIGHT_START` / `NIGHT_END` / `NIGHT_MAX_MA` | `0` / `23:00` / `07:00` / `2000` | 跨午夜夜间慢充保护 |

---

## 从源码编译与测试

在 Linux（如 Ubuntu/Debian）上安装 `gcc-aarch64-linux-gnu`、`binutils-aarch64-linux-gnu`、`zip`、Node.js 和 Python 3 后运行下列命令。一加电量计核对已内置在守护进程中，不依赖额外的 Java 工具。

```sh
# 1. 运行脚本语法检查、C 单元测试、60 点温度回归、闭环 mock 与 WebUI 自动化测试
make test

# 2. 交叉编译静态 ARM64 守护进程并打包可刷入模块 zip
make package
```

在可执行的 Android 私有工作区，也可以使用 Clang 做宿主测试、Zig 的 musl 工具链交叉构建静态 ARM64 包（需要 Make、Node、Python、JDK、zip、LLVM 工具）：

```sh
make test HOST_CC=cc WARN_FLAGS='-Wall -Wextra -Werror' BUILD_EXEC_DIR="$PWD/build/test-bin"
python3 tools/labels/test_labels.py
make package CROSS_CC='zig cc -target aarch64-linux-musl -mcpu=baseline' STRIP=llvm-strip WARN_FLAGS='-Wall -Wextra -Werror'
```

详细内部设计见 [架构设计文档](docs/ARCHITECTURE.md)。

---

## 安全边界与免责声明

- ChargePilot **仅读写充电控制相关节点**，从不修改 CPU/GPU 调频、调度器或系统温控配置文件。
- 禁用、卸载模块或拔掉充电线时，守护进程会自动撤销旁路/停充并恢复原厂默认电流限制。
- 充电参数调校涉及电池安全与寿命，请合理设置温墙与电流上限；使用本模块所产生的风险由使用者自行承担。

---

## 项目署名与历史贡献者

**ChargePilot-tide：玖清雨「软件cccodroid+gpt-6.3-astra」**

- **[luoyi0914](https://github.com/luoyi0914)** — 项目发起、真机测试验证与产品需求定义
- **[Gemini](https://github.com/gemini-code-assist)** — 架构设计、C 守护进程 / WebUI 联合开发、缺陷审计与测试工程
- **[ChatGPT（OpenAI）](https://openai.com/chatgpt/)** — 协助重构 WebUI、完善充电诊断与游戏旁路延迟退出，参与回归测试和版本发布。

欢迎通过 Issue 提交诊断快照或通过 PR 贡献新机型 Profile！

## 下载统计

[![模块安装包累计下载量](https://raw.githubusercontent.com/luoyu0914/ChargePilot-tide/download-stats/downloads.svg)](https://github.com/luoyu0914/ChargePilot-tide/releases)

统计本仓库正式版和测试版的安装包下载次数，约每 6 小时更新。仅计入 `ChargePilot-tide_v*.zip`，不含源码、教程、脚本和校验文件。下载次数不等于用户数。
