# 固件开发指南

Pico Page 的 ESP-IDF 工程，目标为[小纸 Pico](https://dot.mindreset.tech/docs/read_0)（ESP32-S3）。普通安装与更新请使用[官方安装页](https://picopage.wulu.zone/install/)；本页用于从源码构建和设备开发。

## 环境与构建

使用已有的 ESP-IDF v6.1、Python 3.11+ 和 Git。在仓库根目录执行：

```sh
python3 tools/setup_fonts.py --freetype-only
sh tools/build_firmware.sh
```

资源准备脚本下载固定版本的 FreeType，核对 SHA-256 并解包到 `.local/`。构建脚本优先使用已激活的 `idf.py`，否则通过 EIM 调用已安装的 v6.1。首次构建需访问 GitHub 下载固定提交的 BSP。

应用产物为 `firmware/build/pico_page_ota7.bin`，同目录包含 ELF 和 `provenance.json` 来源记录。脚本每次重新配置并核对镜像版本，只构建，不连接或烧录设备。版本来源是 [`version.txt`](version.txt)，构建模式与发布产物规则见[版本管理](../docs/development/versioning.md)。

小纸 Pico BSP 固定在 `.local/read_pico_firmware`，版本由 [`firmware/board/bsp-revision.txt`](board/bsp-revision.txt) 指定，提交与组件许可见 [BSP 审查](../docs/development/bsp-review.md)。板级构建入口、默认配置和补丁集中在 [`firmware/board/`](board/README.md)；补丁应用到构建副本，不直接修改下载的上游检出。工具链定位、sdkconfig 与已知环境差异见[环境记录](../docs/development/environment.md)。

## 硬件与写入边界

| 项目 | 当前目标 |
|---|---|
| 设备 | 小纸 Pico，ESP32-S3，16 MiB Flash、8 MiB PSRAM |
| 显示 | 4.7 英寸墨水屏，按 684 × 1216 竖屏使用，16 级灰阶 |
| 输入 | 触摸屏、K1/K2/K3 电容触摸键、电源键 |
| 数据 | FAT 文件系统 TF 卡；配置与进度以卡上普通文件为准 |

[`partitions.build.csv`](partitions.build.csv) 是全量安装镜像携带的分区表，包含两个 7 MiB 应用槽和 otadata。旧布局设备须通过电脑完整重装才能采用新布局。见[分区迁移方案](../docs/planning/ota-partition-migration.md)。

- **首次安装**：按 D41 擦除内部闪存，从 `0x0` 写入包含 bootloader、分区表和应用的全量镜像。原固件、NVS 和其他内部数据会被清除，TF 卡不受影响。联网更新使用独立的应用镜像。
- **仅更新应用**：只适用于已核对分区与本项目兼容的设备。写入前读回实际分区表和 otadata，确认当前启动槽与目标偏移；联网更新后设备可能从 `ota_1` 启动。不要直接执行构建日志中的默认烧录命令，也不要复用历史设备记录的偏移。
- **校准**：不得改写工厂 VCOM/PMU 校准；VCOM 读取失败时保持面板关闭。整片闪存安装不包含 PMU 中的校准数据。

安装与联网更新的验收范围见[验收清单](../docs/development/acceptance.md)和[开发状态](../docs/development-status.md)。实际分区与写入偏移必须在目标设备核对，历史设备记录不是通用写入指南。

## 开发与验证

`main` 仅启动 `reader_runtime` 的 ESP-IDF 应用循环；该组件与诊断组件通过 `platform_contract` 使用平台端口，由板级构建接入小纸 Pico 实现。阅读、文档解析、排版、存储和同步组件与桌面版共用，纯输入策略位于 `reader_input`。职责与所有权见[架构](../docs/development/architecture.md)，资源和生命周期约束见[嵌入式开发规则](../docs/development/embedded-development.md)。

修改固件前阅读 [AGENTS.md](../AGENTS.md)，按其中的验证表执行 host 回归、必要的 sanitizer 检查和固件构建。固件相关 PR 自动编译 Release 配置并检查镜像版本和 OTA 槽余量。手动构建、路径选择和报告位置见 [GitHub Actions](../docs/development/environment.md#github-actions)。涉及显示、输入、电源或网络的改动另需真机验收。

[桌面开发](../tools/host/README.md) · [测试说明](../tests/README.md) · [平台实现](../docs/development/platform-runtime.md) · [文档导航](../docs/README.md)
