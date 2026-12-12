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
| `predictor.h/.c` | 60 秒滑窗最小二乘线性回归与 45 秒正斜率升温预测 |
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
  其中默认前瞻地平线 $H = 45\text{s}$。
- 设当前生效温墙为 $W$，死区半宽为 $B$（默认 `1.0°C`，最窄支持 `0.3°C`）：
  - `T_now >= W + B` 且斜率 `>= -0.12°C/min` → `tighten_upper`（快速降流）
  - 趋势有效且斜率 `> +0.12°C/min` 且 `T_pred >= W + B` → `tighten_forecast`（提前预降流）
  - 趋势有效且 `T_now < W - B` 且斜率 `<= +0.12°C/min` → `relax_candidate`（满足冷却期后缓慢回升）
  - 其余保持 `hold`。

---

## 4. HAL 能力掩码与写安全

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
