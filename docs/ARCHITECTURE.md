# ChargePilot 架构设计文档

本文档描述 ChargePilot 守护进程 (`charged`)、硬件抽象层 (HAL)、决策引擎与离线 WebUI 的模块划分与数据流，供开发者审计与二次开发参考。

## 1. 总体架构

```mermaid
flowchart LR
    UI["离线 KSU WebUI<br/>(index.html / app.js)"] -->|"原子写 config.conf / games.list"| FS["模块运行目录<br/>/data/adb/modules/charge_pilot"]
    UI -->|"start / stop"| CMD["runtime/charge.request"]
    QS["第三方快捷磁贴 · charge-control.sh"] --> CMD
    CMD -->|"每轮认领一次，保护优先"| D
    FS -->|"mtime+inode+size 热重载"| D["charged (静态 ARM64 C 守护)"]
    D -->|"原子写 status.json / history.csv / daemon.log"| FS
    FS -->|"ksu.exec 只读轮询"| UI
    D -->|"HAL 唯一写者"| SYS["/sys 充电节点 & 厂商 HAL"]
```

### 设计原则
- **单一写者**：只有 `charged` 写入充电控制节点；WebUI 与辅助脚本只通过文件与 `charged` 通信。
- **零外部运行时依赖**：`charged` 静态链接编译为独立 ARM64 ELF，不依赖 `/bin/sh`、`popen()`、`system()` 或外部运行时库；外部 Android 命令（`dumpsys`、`service`、`getprop`、`date`）全部通过 `src/exec_util.c` 直接 `pipe + fork + execv` 并带 2.5s 硬超时回收。
- **严格隔离**：绝不修改 CPU/GPU 调度器与性能模式；绝不把 `input_suspend` 标记为旁路直供 (`TRUE_BYPASS`/`PSEUDO_BYPASS`)。

---

## 2. 源码模块划分 (`src/`)

| 文件 | 职责 |
|---|---|
| `common.h` | 全局常量、枚举（充电源、亮息屏状态、充电模式、HAL 能力掩码、仲裁状态） |
| `exec_util.h/.c` | `pipe + fork + execv` 安全执行器，带 `poll()` 非阻塞读、2.5s 超时强杀与流式行扫描 |
| `config.h/.c` | `config.conf` 与 `games.list` 解析、边界钳制、行内 `#` 注释剥离与 `mtime+inode+size` 热重载 |
| `predictor.h/.c` | 60 秒滑窗最小二乘线性回归与 加权升温预测（默认 90 秒） |
| `engine.h/.c` | 5 层严格优先级仲裁状态机、非对称热步进器与各类迟滞防抖状态 |
| `hal.h/.c` | 3 级 HAL 探测、写权限位 (`0222`) 校验、电流符号/单位归一化、OEM 漂移重断言与原厂基线恢复 |
| `scene.h/.c` | 亮息屏判定（背光归零快路径 + `dumpsys power`）、轻量前台包名提取（`dumpsys window displays`）、本地时区缓存 |
| `telemetry.h/.c` | 原子写入 `status.json`、720 行滚动 `history.csv`、256KB 轮转 `daemon.log` 与 `--probe-only` JSON |
| `main.c` | `fcntl` PID 单例锁、信号处理、禁用/卸载/重探测监听、Dry-Run 切换即刻恢复与主循环 |

---

## 3. 预测式温控算法 (`src/predictor.c`)

- 维护最近 `60s` 的 `(monotonic_s, temp_deci_c)` 样本窗口；至少具备 `span >= 50s` 且 `n >= 8` 时视为趋势有效。
- 计算线性斜率 $k$（单位 `0.1°C/s`），仅对正斜率做前瞻预测：
  $$T_{\text{pred}} = T_{\text{now}} + \max(0, k) \times H$$
  前瞻时长 H 默认 90 秒，可设 15–300 秒。诊断保留完整预测值，另报 `control_temp_c`：
  `T_ctl = T_now + w × (T_pred - T_now)`，`w = 0.5`（H ≤ 90），否则 `w = 90 / (90 + H)`。降温或趋势无效时，判定温度等于实温。硬红线、温度旁路继续直接用实温。
- 当前温墙 W、死区半宽 B（默认 1.0°C，最窄 0.3°C）：
  - `T_now >= W + B` 且斜率 `>= -0.12°C/min` → `tighten_upper`。
  - 趋势有效且斜率 `> +0.12°C/min` 且 `T_ctl >= W + B` → `tighten_forecast`。
  - 趋势有效、`T_ctl < W - B`、斜率 `<= +0.12°C/min` 且较最近 12 秒内的最低样本回升不足 0.2°C → `relax_candidate`。其余 `hold`。
- 降流步进不变。限流后按 `W - B - T_ctl` 分档回升：不足 1°C 每 15 秒 +400 mA；1 至不足 2°C 每 12 秒 +750 mA；至少 2°C 每 9 秒 +1000 mA。温控输出已达 6000 mA 时，间隔增加 3 秒、步长减至八成。距上次收紧及回升均须满足间隔，实际按采样触发，不累补。其他上限独立生效。
- 采样失败后清空趋势，不解除现有控制；温控限流期间轮询间隔最长 6 秒，避免长轮询无法收集足够样本。策略事件记录当时的 `horizon` 和 `control`，旧事件缺失字段留空，历史 CSV 格式不变。

---

### 旁路保持和空闲采样

- `GAME_BYPASS_GRACE` 仅延续已成功请求的有线游戏旁路。`GAME_BYPASS_GRACE_SEC` 范围 1–300，旧配置缺失时取 15。首次检测到切出时按 `CLOCK_BOOTTIME` 固定截止时间。切到其他非游戏应用不续期，回到游戏取消倒计时；锁屏、规则变更或保护接管时清除计时。当前应用的低上限仍然有效。`game_grace_sec` 表示剩余秒数，`game_grace_duration_s` 表示配置秒数。
- 退出旁路失败时重试，不提前提高有线上限；诊断的 `deferred` 表示本轮上调延后，不表示写入成功。断电后仍会重试未完成的旁路释放。
- 未插电持续稳定时，按 `UNPLUG_POLL_SEC` 检测有线、无线、AC 及电池充电状态，默认每 15 秒一次。合并完整采样及写盘，默认约每 45 秒一次。检测到电源切换、配置重载、待恢复硬件或临时会话时不跳过完整处理。界面隐藏时停止轮询，显示时未插电约 10 秒刷新一次，旁路倒计时约 1 秒刷新一次。

## 4. HAL 能力掩码与写安全

`caps` 表示已发现接口，不是写许可。`control_configured` 只由本地匹配到可用接口的 Profile 或显式覆写设定。未匹配的 MCA 和通用探测只有诊断用途；主循环据此强制仅观察，HAL 写入与恢复入口也独立检查。部分 Profile 不会借用其他探测接口。Profile 可声明 `MATCH_MODEL` 精确匹配 `ro.product.model`，旧配置没有该字段时仍按代号匹配。此版本不自动验证系统或内核版本。

WebUI 的 `compat.js` 在展开适配中心时调用 `device-catalog.sh info` 读取选定公开属性。只有主动查询才调用 `lookup`，通过固定域名、校验证书的系统 curl 获取 JSON，限制代号字符、响应大小及超时；响应仅作为文本展示，不由守护进程读取。导出按允许列表另建 JSON，不复用完整诊断快照。

```c
HAL_CAP_WIRED_CURR     = (1u << 0)  // 有线连续限流
HAL_CAP_WIRELESS_CURR  = (1u << 1)  // 无线连续限流
HAL_CAP_TRUE_BYPASS    = (1u << 2)  // 独立真旁路节点
HAL_CAP_PSEUDO_BYPASS  = (1u << 3)  // 厂商旁路接口 + 低流保护
HAL_CAP_CHARGE_DISABLE = (1u << 4)  // 仅停充电池（不切断供电）
HAL_CAP_INPUT_SUSPEND  = (1u << 5)  // 切断输入供电（仅限停充回退，严禁用于旁路）
```

- **Root `0444` 节点过滤**：Linux Root 下 `access(path, W_OK)` 对只读 sysfs 仍返回 `0`，因此 `is_writable_node()` 强制校验 `(st.st_mode & 0222) != 0`。
- **原厂基线恢复**：拔线、切入 `DRY_RUN=1`、重新探测、收到 `SIGTERM`/`SIGINT`/`SIGHUP` 或检测到 `disable`/`remove` 时，只要硬件曾被修改（`touched_hardware`），均立即撤销旁路/停充并写回安全原厂限流基线。
