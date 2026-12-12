# Changelog

All notable changes to **ChargePilot** (by `luoyi0914 & Gemini`) are documented in this file.

## [v1.1.0-beta.8] - ChargePilot-tide 首个公开测试版

- 模块、WebUI 和安装包更名为 ChargePilot-tide，更新渠道迁移至 `luoyu0914/ChargePilot-tide`。
- 保留 `charge_pilot` 内部 ID，支持从原版覆盖升级；附带中文离线使用手册。
- 承接 beta.7 的本机云控分类、临时充电设置和电池侧功率诊断，此次更名不改变充电策略。

## [v1.1.0-beta.7] - 本地测试版

- 应用默认跟随本机云控分类；当前云控优先于历史分类和旧游戏名单，保留手动指定分类、仅跟随全局和逐项覆盖。

## [v1.1.0-beta.6] - 本地测试版

- 策略搜索包括当前 Android 用户的已安装应用，不再只搜索已导入或设过规则的应用。
- 内置离线应用名称读取器，无需手机预装 aapt；读不到名称时仍可按包名搜索。

## [v1.1.0-beta.5] - 本地测试版

- 修复低电流采样单位误判导致的电池侧功率尖峰。
- 全局配置读取失败时禁用全局设置及节点覆写保存，支持重试。
- 采样中断时不再把上次读数显示为当前实测。

## [v1.1.0-beta.4] - 本地测试版

- 重做概览、策略和诊断；趋势新增时间刻度与电池侧功率。
- 新增由守护进程处理的本次临时调整，不写永久配置。

## [v1.1.0-beta.3] - 本地测试版

- WebUI 隐藏时暂停遥测轮询；历史曲线只在仪表盘可见且数据变化时重绘，慢响应不叠加轮询。守护进程采样和充电策略不变。

## [v1.1.0-beta.2] - 本地测试版

- 修正首次打开分应用规则时缺少手动规则文件的 WebUI 桥接兼容性；保存锁兼容 Android 系统 shell。

## [v1.1.0-beta.1] - 本地测试版

- 分应用配置按「全局 → 分类 → 包名」逐项继承，允许恢复继承；夜间例外只接受逐应用设置。
- 只读导入已验证的小米显示云控场景，不替换厂商温控。区分真旁路和伪旁路，保留已有游戏配置兼容性。
- 新增应用配置命中、分类及锁屏保留遥测。无可验证的后台活动信号时按超时退出。

## [v1.0.4] - 2026-12-10

- 临时测温失败不再重置充电会话；读数恢复后保留手动停充状态。
- 真旁路写入失败时显示「旁路未生效，等待重试」，写入成功后再显示旁路中。
- 关闭温度旁路时，不再用闲置的旁路阈值阻止保存高温硬红线。

## [v1.0.3] - 2026-12-10

- 新增可选的有线温度真旁路：达到进入温度时旁路，冷却到退出温度后恢复；不将低电流或输入挂起误当成真旁路。
- 前台游戏策略可选「旁路」或「仅限流」；游戏限流不会抬高现有温控或夜间上限。
- 支持通过第三方 Root Shell 快捷磁贴执行 `charge-control.sh toggle`，复用首页开始 / 停止充电的控制通道。

## [v1.0.2] - 2026-12-06

- 首页「充电模式快捷切换」新增单个「停止充电 / 开始充电」按钮，按钮跟随守护进程状态更新，不修改已设的电量上下限。
- 保留上限停充和下限恢复。若在上限自动停充后手动开始，可继续充过本次上限；电量回到上限以下后，下次达到上限仍会停充。拔线后清除本次手动状态。
- 高温硬保护优先；未连接电源、试运行、设备不支持停充或守护进程状态过期时，不允许手动切换。

## [v1.0.1] - 2026-12-03

### Fixed
- **P0 根治守护进程 100% CPU 死循环与卡死 (`src/scene.c`)**：修复 `scene_extract_pkg_from_focus_line()` 在遇到不含 `/` 但含 `}` / `)` 的系统窗口（如 `NotificationShade`、`StatusBar`、`PopupWindow`、锁屏界面）时指针不前进导致单核满载过热与 `status.json` 停滞的问题。
- **子进程执行防挂死 (`src/exec_util.c`)**：为所有 `fork+exec` 外部命令调用增加 `poll()` 非阻塞读取与 2.5 秒硬超时，超时自动 `SIGTERM -> SIGKILL` 回收，命中目标行后立即终止子进程并开启 `FD_CLOEXEC`。
- **WebUI 空白趋势图提示修复 (`module/webroot/app.js`)**：尚未产生 `history.csv` 时仍调用 `renderChart([])`，正确展示占位提示文字而非空白框。

### Improved
- **大幅降低系统开销与唤醒次数**：
  - 前台检测从全量 `dumpsys window` 切换为轻量 `dumpsys window displays`（间隔 `8s`），且在 `mCurrentFocus` 为系统遮罩时自动回退检查 `mFocusedApp`。
  - 背光读到 `0` 时零 `dumpsys` 直接判定息屏；亮屏/AOD 场景每 `12s` 通过 `dumpsys power` 校验。
  - 主循环 `sleep_interruptible()` 改用单次可中断 `nanosleep`，消除 200ms 轮询切片（减少 15~75 倍待机唤醒），PID 锁加 `O_CLOEXEC` 并忽略 `SIGPIPE`。
- **WebUI 心跳监控与诊断增强**：
  - `status.json` 超过 60 秒未更新时顶部标红提示「心跳超时」告警。
  - 诊断快照 JSON 自动附带 `daemon.log` 最近 60 行（`log_tail`），保存配置保留 `UNPLUG_POLL_SEC`。
- **硬件适配完善**：
  - 根据真机实测更新 `profiles/warsaw.conf` 的 `WIRED_MAX_MA=22000`（原厂默认读回 `22000000 uA`）。
  - `hal_read_sensors()` 增加 `ac/online` 与 `battery/status == Charging` 插电兜底，提升通用机型兼容性。
  - `uninstall.sh` 在 `SIGTERM` 4 秒超时后补充 `SIGKILL` 兜底；`module.prop` 接入 `updateJson` 在线更新。

## [v1.0.0] - 2026-12-02

### Added
- 初始发布通用多机型 Android Root 充电管理模块 ChargePilot：
  - 原创静态 ARM64 C 守护进程 `charged`（零 `popen()`/`system()` 依赖）。
  - 预测式双温墙温控（60s 线性回归 + 45s 正斜率预测 + 非对称步进 + 硬红线）。
  - 直接恒流模式 (`cc`) 及 `CC_BYPASS_THERMAL_WALL` 开关。
  - 三路有线旁路直供（手动 / 前台游戏自动匹配 / SOC 上限真旁路维持）与低电保底回差保护。
  - 电量区间迟滞保护与跨午夜夜间慢充封顶。
  - 多机型分层 HAL（手动覆写 > `profiles/<device>.conf` > `auto:xiaomi_mca` > `auto:generic_psy` > 自动 Dry-Run），内置 `warsaw.conf` 与 `example.conf`。
  - 零依赖纯离线 4 标签 KernelSU WebUI 与只读硬件探测脚本 `probe_device.sh`。
