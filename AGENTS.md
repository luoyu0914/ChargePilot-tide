# ChargePilot-tide 开发指南

本指南适用于整个模块仓库。使用中文交流，从仓库根目录运行命令。
先检查 `git status --short --branch`，保留已有改动和未跟踪文件，不重置工作区。

## 架构与职责

- `src/main.c` 管理 `charged` 生命周期和采样循环；`src/config.c` 解析配置。
- `src/hal.c` 负责探测、读写、回读及恢复。厂商专用逻辑留在对应适配层（如 `src/oplus.c`、`src/op_control.c`），不要在策略或 WebUI 中直接写节点。
- `src/engine.c` 组合充电策略，`src/predictor.c` 预测温度。`src/tide_guard.h` 处理保护条件，`src/tide_pilot.h` 处理实验性有线授权。
- `src/telemetry.c` 输出状态，`src/history.c` 管理采样归档。改动数据格式时同步检查 WebUI、历史读取、快照导出和升级兼容性。
- `module/` 是安装包内容：`customize.sh` 负责安装迁移，`service.sh` 启动服务，`profiles/` 存放机型配置，`webroot/` 是离线 WebUI。

## 构建

- Linux CI：以 `.github/workflows/ci.yml` 为准。主机测试需要 Make、C 编译器、Python 3、Node.js、Zstd 开发库和命令行工具。
- 发布构建使用 ARM64 GNU 交叉工具链、目标架构的 `libzstd.a` 和 zip/unzip。按 CI 设置 `ZSTD_CROSS` 后运行 `make daemon` 和 `make package`；用 `unzip -t` 校验生成的 ZIP。勿将主机库链接到目标程序。
- Android / Termux：将当前源码（含相关未跟踪文件）复制到 `~/workspace` 下的私有目录再编译、测试。共享存储仅用于同步与交付。用 `$TMPDIR`，并行构建前检查 `cc-mem jobs`。本机使用动态链接，不直接运行默认静态交叉构建目标。

## 测试

Linux 上运行 `make test` 执行 CI 回归。该目标**不包含** `make test-wired-pilot`；改动有线控制、MCA 探测或授权时单独运行后者。

Android 私有副本中可用以下命令做针对性检查，按改动选择目标：

```sh
make -j1 HOST_CC=clang WARN_FLAGS='-Wall -Wextra -Werror' \
  BUILD_EXEC_DIR="$PWD/build/test-bin" \
  lint test-engine test-tide-guard test-wired-pilot
node tests/test_webui.mjs
sh tests/test_device_catalog.sh
```

- 温控改动追加 `test-thermal-quick`，守护进程改动追加 `test-tide-daemon`，沿用上述 Make 参数。
- 应用策略界面另跑 `node tests/test_app_ui.mjs`。修改控制逻辑时覆盖失联、拔线、原厂接管和退出恢复。
- 使用临时目录与模拟 sysfs；手动运行测试守护进程时同时指定 `--moddir` 和 `--sysfs-root`，均指向隔离的测试目录。模拟通过不等于真机验证。

## 控制与发布边界

- 自动探测、机型库收录和读数一致均不授予写权限。保留原厂保护与让权逻辑，失读不得放大电流，零值不得作为充电恢复基线。
- 通用接口准入是规划目标，不是现有授权：同一接口族至少两款不同机型各完成两轮真机验证并审核，再允许其他设备经本机自检和用户授权启用。不同控制能力分别验证。
- `CP_PILOT_TEST` 和 `CP_TIDE_FIXTURE` 仅用于测试；正式包不得启用实验性的 `CP_WIRED_PILOT`。Beta、RC 应为预发布，打标签前核对 CI 的实际分类规则。
- 不提交凭据、私有报告或运行时数据。未经明确确认，不执行真机写入、推送、打标签、发布或部署。交付时说明实际测试结果和未验证项。
