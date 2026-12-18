# 新机型 Profile 适配与贡献指南

ChargePilot 支持免配置自动探测（`auto:xiaomi_mca` / `auto:generic_psy`），但为你的机型添加专属 `module/profiles/<device>.conf` 可以明确电流单位、最大电流上限、电流正负号方向及厂商特色节点，获得最稳定的控温与旁路体验。

---

## 第一步：获取只读报告

在「诊断 → 设备适配中心」确认仅观察模式已生效，再在未插电、正常有线供电、无线供电（可选）时各采一次，保存本地适配报告；分享前请自行检查并脱敏。该报告用于初筛，不足以证明充电控制功能有效。以下脚本可用于补充只读数据。

从 [Releases](https://github.com/luoyu0914/ChargePilot-tide/releases) 或仓库根目录获取 `probe_device.sh`，在 Root 终端执行：

```sh
su -c "sh /sdcard/Download/probe_device.sh"
```

> 该脚本**严格只读**，仅调用 `getprop`、`ls`、`cat` 与 `service check`，不会向任何 `/sys` 节点写入数据。

脚本会输出：
1. `ro.product.device`（即 Profile 文件名 `<device>`）与机型/内核版本。
2. 电池实时传感快照（`temp`、`capacity`、`voltage_now`、`current_now` 正负号、`usb/online`、`wireless/online`）。
3. 常见小米 MCA 与通用 `power_supply` 控制节点的存在性与实际写权限位（`[FOUND/rw]` vs `[FOUND/ro]`）。

---

## 第二步：编写 `module/profiles/<device>.conf`

参考模板 [module/profiles/example.conf](../module/profiles/example.conf) 与基准配置 [module/profiles/warsaw.conf](../module/profiles/warsaw.conf)：

```ini
# ChargePilot device profile: <device> (<Brand Model>)
# 仅填写实测可写且确实生效的节点；留空不会启用其他自动探测接口。
MATCH_MODEL=<经核对的 ro.product.model 值>

WIRED_NODE=/sys/class/power_supply/battery/constant_charge_current_max
WIRED_UNIT=uA
WIRED_MAX_MA=12000

WIRELESS_NODE=/sys/class/power_supply/wireless/current_max
WIRELESS_UNIT=uA
WIRELESS_MAX_MA=5000

# 真旁路节点（严禁填写 input_suspend！）
# BYPASS_NODE=/sys/devices/platform/soc/soc:smart_charge/smart_bypass
# BYPASS_ON=1
# BYPASS_OFF=0

# 独立停充节点（优先 charging_enabled / charge_disable，而非 input_suspend）
# STOP_NODE=/sys/class/power_supply/battery/charging_enabled
# STOP_ON=0
# STOP_OFF=1

# 小米 HyperOS IMiCharge HAL 支持（非小米机型请设为 0）
USE_MICHARGE_BYPASS=0
USE_MICHARGE_STOP=0

# 充电时 battery/current_now 的符号：负数填 -1，正数填 1，不确定填 0（自动学习）
CURRENT_SIGN_CHARGING=0
```

---

## 第三步：安全验证流程

1. 将写好的 `<device>.conf` 放入 `/data/adb/modules/charge_pilot/profiles/`（或先在 WebUI「硬件诊断」页用手动覆写测试）。
2. 开启 **Dry-Run 试运行**，在诊断页点击「重新探测硬件」，确认：
   - 命中后端显示 `profile:<device>`；
   - 能力表中各项节点与单位无误；
   - 充电时 WebUI 首页实时电流为**正数**，拔线放电时为**负数**。
3. 关闭 Dry-Run，使用恒流模式（如设为 `3000 mA`）验证实际充电电流确实随目标值下降，且拔线/切回 Dry-Run 后恢复原厂快充速度。

---

## 第四步：提交 PR 或 Issue

- **直接提交 PR**：新增 `module/profiles/<device>.conf`，并在 PR 描述中附上 `probe_device.sh` 输出与实测限流前后电流对比。
- **提交适配申请**：使用本仓库的「新机型 Profile 适配申请」Issue 模板，粘贴 `probe_device.sh` 输出，我们会协助整理并合入。
