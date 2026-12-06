# Pico Page verification paths

Choose the entries touched by the task. Use the linked project documents for detailed behavior and acceptance requirements.

| Feature | Verification entry | Existing authority |
| --- | --- | --- |
| Open, turn, and resume a book; capture a UI screen | [Host reading](reading.md) | [Desktop guide](../../../../tools/host/README.md), [test guide](../../../../tests/README.md) |
| Resume a position between Read Pico and KOReader | [KOReader sync](sync.md) | [Sync runtime](../../../../docs/development/sync-runtime.md), [acceptance matrix](../../../../docs/development/acceptance.md#koreader-与网络) |
| Force refresh, read, and load images on hardware | [Device interaction](device.md) | [Device diagnostics](../../../../docs/development/device-diagnostics.md#工作台) |
| Compare workbench reports | [Report comparison](report-comparison.md) | [Device diagnostics](../../../../docs/development/device-diagnostics.md#工作台) |
| Sleep, power, USB and TF on hardware | No scripted entry; follow the PW cases and `tools/usb_reset_stress.py` for PW08 | [Display and power](../../../../docs/development/acceptance.md#显示电源和设计), [file and storage](../../../../docs/development/acceptance.md#文件配置缓存) |
| Responsiveness and performance | Raw logs summarized with `tools/summarize_reader_perf.py` under the same conditions | [Responsiveness](../../../../docs/development/acceptance.md#阅读响应性专项) |

Report the paths actually exercised and the evidence each produced. Hardware paths require current task authorization.
