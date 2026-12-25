# 开发状态

本页记录主线的当前状态。各版本面向用户的变化见[更新日志](https://picopage.wulu.zone/changelog/)，后续功能见[路线图](planning/roadmap.md)，问题跟踪见 [Issues](https://github.com/eMUQI/pico-page/issues)。

## 当前版本

主线版本为 [1.0.0](releases/1.0.0.md)。当前发布版本见 [GitHub Releases](https://github.com/eMUQI/pico-page/releases/latest)。双 4 MiB 布局的 [OTA 清单](https://picopage.wulu.zone/firmware/manifest.json)固定提供 0.6.2，双 7 MiB 布局使用[独立清单](https://picopage.wulu.zone/firmware/ota-v2/manifest.json)；旧布局设备需通过[官网安装页](https://picopage.wulu.zone/install/)完整重装一次，见[分区迁移方案](planning/ota-partition-migration.md)。

## 已知限制

- 原书排版是 EPUB 的默认排版，仍为试验功能；部分书首次打开有明显等待，全书页数需要后台统计。支持范围见[原书排版](development/original-layout.md)。
- 跨章或跨分段时仍可能等待数秒。翻页会跳过没有可显示内容的 EPUB 章节；其中含有内嵌样式、未解析的背景声明或不支持的结构时，从目录或链接进入会提示错误。
- USB 文件传输期间，TF 卡扇区读写失败会使本次传输中的卡保持不可用，电脑可能长时间重试，见 [USB 文件传输](development/usb-storage-runtime.md)。
- KOReader 接续只在两端位置能精确对应时提供，含表格等复杂结构的章节不提供，见[同步说明](development/sync-runtime.md)。
- 繁体中文、英文和越南文界面的译文仍在校对，见[界面多语言](development/localization.md)。
- 设备不验证固件发布者的签名，只应从官网安装或更新。

## 验证

各项行为的验证要求和数值目标见[验收清单](development/acceptance.md)。host 测试、固件构建、发布和真机验证是不同的结论，PR 描述分别写明实际执行的检查和未覆盖的范围。
