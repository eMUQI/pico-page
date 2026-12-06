# 验证入口

按[开发环境](../docs/development/environment.md)准备固定字体和依赖，在仓库根目录配置、构建后运行 CTest。测试名称和条件注册以当前构建目录为准。

```sh
cmake -S . -B build/host -DCMAKE_BUILD_TYPE=Debug
cmake --build build/host --parallel 4
ctest --test-dir build/host -N
ctest --test-dir build/host --output-on-failure
```

`-N` 只列举已注册的测试；需要 Node.js 的入口在找不到 Node 时不注册，不能以跳过代替验证。显示补丁验证加 `-DPICO_PAGE_TEST_BSP_WAVEFORM=ON`，配置时调用 `tools/setup_bsp.sh` 准备固定 BSP，首次需要网络，CI 的 Debug 与 sanitizer 均启用。诊断埋点用 `-DPICO_PAGE_HOST_TRACE_EVENTS=ON`，见[设备诊断](../docs/development/device-diagnostics.md)。

测试 EPUB 由脚本生成。请勿提交个人书籍。`app_test` 使用 `setup_fonts` 下载的完整文楷字体。运行 `ctest --test-dir build/host -R '^app$' --parallel 4 --no-tests=error --output-on-failure` 会执行全部应用套件。可用 `ctest -N` 查看 `app_` 开头的套件名，再按名称运行单个套件。`host_reading` 用桌面程序 `pico_page` 和临时卡，依次检查从书库打开、跨章翻页、K2 全刷、休眠保存和重启后继续阅读，截图与 `result.json` 保留在构建目录的 `host-reading/`。墨水屏、TF 掉电、真实账户与 KOReader 接续按[验收清单](../docs/development/acceptance.md)另行验证。

## 公开 EPUB 样本

阅读与同步对照使用两本 Project Gutenberg 的 EPUB 3，下载到忽略目录 `.local/public-books/`，不加入 Git；结果只适用于下列摘要。

| 作品 | 下载 | SHA-256 |
|---|---|---|
| 鲁迅《阿Ｑ正傳》 | [25332 EPUB 3](https://www.gutenberg.org/ebooks/25332.epub3.images) | `5dcf5341be4b59461f61854c023ddcc38af52655dd8e60bed99bbec241545125` |
| 鲁迅《吶喊》 | [27166 EPUB 3](https://www.gutenberg.org/ebooks/27166.epub3.images) | `373fcf0e86d48201b0ba317e15e5ae7dbdf3d33f26223c88950341395c7f2ba4` |

```sh
sh tools/check_public_books.sh .local/card/Fonts/LXGWWenKai-Regular.ttf \
  .local/public-books/lu-xun-aq-25332.epub .local/public-books/lu-xun-nahan-27166.epub
```

同步位置对照见[真实引擎对照](../docs/development/sync-runtime.md#真实引擎对照与复现)。

## Host 工作量与性能探针

CTest 中的工作量测试以确定性的访问次数或计算上界断言，耗时用于同条件对比。
Host 计时包含线程调度，日志用 `tools/summarize_reader_perf.py` 汇总。

| 目标 | 用途 |
|---|---|
| `tools/epub_probe.py` | 输出指定章节的正文、Unicode 标量位置映射和原书摘要 |
| `library_work_probe` | Linux 书库首屏、目录切换、快速翻屏、返回书库的文件调用、历史匹配、堆分配及耗时（CTest `library_work`） |
| `large_epub_probe` | 300／3,000 章合成 EPUB 的开书、跳转、封面和缓存回收工作量（CTest `large_epub_work` 只检查上界） |
| `image_cache_bench` | 整页图片缓存冷／热路径耗时与像素一致性 |
| `chapter_stream_probe` | 原路径与顺序续读的章节解析对照 |
| `css_probe`、`tools/survey_epub_css.py` | CSS 模块的单文件检查、模糊测试和本地书库匿名调研；调研输出放忽略目录，书籍只读 |

### 书库实验复现方法

探针每次创建独立的临时卡，使用内置字体和异步内容模式。
根目录含 480 本书和一个含 192 本书的子目录，八分之一为带封面图片的合成 EPUB，其余为 TXT。
最近记录有 128 条，覆盖两个目录。
每 16 本有两本含进度，其中一本有百分比缓存。
首次进入时封面缓存为空。
随后进入子目录、连续前翻四屏和回翻四屏、返回父目录、从设置返回、打开并保存一本书再返回。
连续翻屏阶段每次只完成显示帧，八次输入完成后才调度空闲工作。
`library_async` 另行覆盖慢读取与输入并发。
每次运行重建应用和测试卡，操作系统的页缓存由 Host 管理。

```sh
cmake --build build/host --target library_work_probe --parallel 4
mkdir -p .local/verification/library
for delay in 0 250; do
  for sample in 1 2 3 4 5; do
    build/host/library_work_probe build/host/document-fixtures/image-cover.epub "$delay" \
      > ".local/verification/library/work-$delay-$sample.log" || exit 1
  done
  python3 tools/summarize_reader_perf.py .local/verification/library/work-"$delay"-*.log
done
```

第二个参数指定每次被探针包装的文件调用前等待的微秒数，默认 0。
`owner` 与 `worker` 分别计入应用调用线程与后台线程。
`opendir`、`readdir` 单列，`stat` 合计 `stat/lstat/fstat`，`open` 合计 `open/fopen`，`read` 合计 `read/fread`，含失败调用。
这些指标统计项目直接调用的 API。
系统库内部操作和 TF 卡的物理访问量须另测。
`rank_comparisons` 统计目录条目与最近记录匹配所用的比较，包括匹配索引的排序和查找。
`*_titles` 含触发操作、Host 完成反馈帧和首屏书籍可选择的时间。
`*_idle` 单计其后补齐封面与状态的时间。
首帧包含应用启动与初始字体设置，阅读后返回包含必要的保存工作。
`live_bytes` 及 `peak_bytes` 是自创建 ReaderApp 起，在已包装的分配入口观察到的当前与峰值字节数，排除系统库内部的分配。

以 `8fb0f2f` 为基线时，在旧扫描的内层循环每次检查一条历史记录时递增相同的 Host 计数器。
以下为同一合成卡在 Linux Debug 构建中的计数，箭头两侧为基线与优化后的值。

| 操作 | 应用线程 readdir | 应用线程 stat | 应用线程 open / read | 最近匹配比较 |
|---|---:|---:|---:|---:|
| 启动到可选择书名 | 544 → 544 | 624 → 47 | 26 / 5 → 12 / 3 | 55,393 → 4,573 |
| 进入子目录到可选择书名 | 219 → 0 | 323 → 0 | 16 / 4 → 0 / 0 | 22,496 → 2,576 |
| 连续翻屏八次，合计 | 0 → 0 | 729 → 0 | 57 / 7 → 0 / 0 | 0 → 0 |
| 返回父目录到可选择书名 | 544 → 0 | 599 → 0 | 22 / 10 → 0 / 0 | 55,393 → 4,573 |
| 从设置返回 | 0 → 0 | 21 → 0 | 0 / 0 → 0 / 0 | 0 → 0 |
| 从正文返回到可选择书名 | 545 → 0 | 600 → 23 | 21 / 8 → 5 / 0 | 55,362 → 4,634 |

本样本的 Host 文件系统提供目录项类型。
后台扫描子目录仍调用 `readdir` 219 次和 `stat` 11 次。
从正文返回时复用受控存储中的当前目录，后台调用 `readdir` 0 次。
