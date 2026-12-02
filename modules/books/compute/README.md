# 阅读文档转换组件（`epd/reader-document`）

`epd/reader-document`（组件与线协议版本均为 `6`）在 ACPU 上流式解压并解析 **EPUB、MOBI/AZW/AZW3、Markdown、TXT 与独立 HTML/XHTML** 文档，按需通过管道向 HCPU 拉取源文件分块并输出结构化正文、目录、源位置锚点、内联注释及打包后的 GRAY4 插图。

- **核心头文件**：`book_compute.h`（同步转换 API）、`document_wire.h`（跨核 Wire v6 协议）、`book_entry.h`（EPUB 包入口元数据复用）、`book_timing.h`（互斥阶段计时）。
- **HCPU 封面提取快路径**：正文解析始终在 ACPU 执行；针对书架批量扫描 EPUB 书名与封面，`modules/books/document/document_cover_fast.inc` 提供 HCPU 硬件加速快路径（miniz + SF32LB57X 硬件 JPEGD / TJpgDec + 硬件 EPIC L8 缩放），遇到非基线格式或超限时自动无损回退至 ACPU `BOOK_DOCUMENT_METADATA_ONLY` 会话。

## 一、同步转换接口契约

```c
int book_compute_convert_at(const char *path, const book_sink_t *sink,
    const book_allocator_t *allocator,
    const book_compute_resource_ops_t *resources, void *resource_user,
    const book_compute_selection_t *selection,
    const book_compute_observer_t *observer,
    char *error, size_t error_capacity);
```

- **选区控制（`book_compute_selection_t`）**：包含 `spine`、`anchor_byte`、`flags`、`slice_bytes`、`context_bytes`、`skip_utf8`、`format_hint`、`note_target` 与可选 `entry`（`book_entry_t *`）。其中 `SELECT_CHAPTER` 选择指定 EPUB `spine` 或 TXT 字节切片，`CONTEXT` 请求目标点前文，`NOTE` 按 `note_target`（`resource#fragment`）提取内联注释，`format_hint = 6` 显式指定独立 HTML/XHTML（`.xhtml`/`.html`/`.htm`/`.xht` 亦可自动识别，章节索引为 `0`）。`book_compute_convert()` 保留整书转换入口。
- **观察器回调（`book_compute_observer_t`）**：输出章节映射（`chapter`）、目录项（`toc`）、源位置锚点（`location`）及可选的 EPUB 入口缓存回写（`entry_buffer` / `entry_ready`）；回调传入的字符串指针仅在当次同步调用栈内有效。
- **资源 I/O 与取消语义（`book_compute_resource_ops_t`）**：提供 `stat / open / read_at / close / dir_open / dir_next / dir_close`。`read_at` 允许短读，仅在到达文件末尾时返回 `0`；缺数据时回调可挂起当前协作 fiber，供数恢复后沿同一调用栈继续执行。取消由 `sink.cancelled` 或资源回调返回 `BOOK_CANCELLED` 触发；单实例禁止并发重入（I/O 前重入立即返回 `BOOK_COMPUTE_BUSY = -7`），所有退出路径均保证释放解析内存并关闭已打开资源。

## 二、多格式章节选择与源位置恢复

为保证调整字号、行距、字体或横竖屏旋转后阅读位置不漂移，转换器输出与排版无关的源锚点 `{spine, source_offset, unit, skip_utf8}`（转换器自身不执行分页）：

| 文档格式 | 定位单位（`unit`） | 选章与恢复策略 |
| --- | --- | --- |
| **EPUB / 独立 XHTML** | `BOOK_SOURCE_BODY_UTF8`（`2`，章节规范化 `TEXT` 的 UTF-8 字节偏移，段落与图片事件不累加） | `BODY_ONLY` 路径仅解析目标 `spine` 正文并发布目标章映射（不解压无关章节），支持 `ENTRY_CACHE` 复用包入口元数据；全书目录由独立 `NAV_ONLY` 会话后台补齐。章节稳定 ID 为规范化 `href`（分包文件为 `zip!href`）；当 `anchor_byte = UINT32_MAX` 且带 `CONTEXT` 时自动定位并输出章末前文 |
| **TXT** | `BOOK_SOURCE_FILE_BYTE`（`1`，原文件字节偏移） | 读取前 4,096 字节启发式识别编码（UTF-8 / UTF-16LE / UTF-16BE / GBK，只读 GBK 码表占 47,880 B；非法码元与 NUL 替换为 `U+FFFD`），从目标偏移向前最多回扫 `64 KiB` 寻找段落边界并以默认/最大 `64 KiB` 前向切片流式输出（无段落边界时标记 `FRAGMENT`；恢复时前进 `skip_utf8` 个规范化文本字节） |
| **Markdown / MOBI** | `DOCUMENT_SOURCE_SPOOL`（`3`，宿主侧转换记录游标） | MOBI/AZW/AZW3 通过资源回调端口执行整书解压解析（加密或不受支持特性返回 `UNSUPPORTED`）；宿主优先命中同源且同 `DOCUMENT_CONVERSION_VERSION` 的本地 spool 记录，未命中时由 ACPU 重新转换并在记录发布后恢复 |

每条选区 `TEXT` 事件（最长 `1,024` UTF-8 字节且保持字符完整）前均紧邻发送真实起点的 `SOURCE_ANCHOR`；`context_bytes` 默认 `12 KiB`、上限 `64 KiB`。

## 三、跨核 Wire v6 协议

远端注册符号为 `epd_document_remote_ops`（`BOOK_DOCUMENT_VERSION = 6`、`BOOK_DOCUMENT_WIRE_VERSION = 6`）。

### 1. `OPEN` 请求字段映射

| 字段 | 含义与默认规则 |
| --- | --- |
| `path` | 以 `\0` 结尾的源文件路径 |
| `values[0]` | `wire_version = 6` |
| `values[1]` | 会话私有内存预算，`0` 表示默认 `1.75 MiB`，硬上限 `1.75 MiB`（`NOTE` 模式下封顶 `512 KiB`，即 `BOOK_DOCUMENT_NOTE_BUDGET`） |
| `values[2..3]` | 插图最大目标宽高，`0` 默认 `684` / `1216` |
| `values[4]` | 目标 `spine`（从 `0` 起始） |
| `values[5]` | 请求的 `source_offset` / `anchor_byte` |
| `values[6]` | 模式控制位掩码（见下表） |
| `values[7]` | TXT 前向切片字节数，`0` 默认 `64 KiB` |
| `offset` | 前文 `context` 字节预算，`0` 默认 `12 KiB`（上限 `64 KiB`） |
| `size` | `skip_utf8`；在 `NAV_ONLY` 模式下表示宿主已接收的章节/目录事件条数 |
| `flags` | `0` 自动识别扩展名；`6`（`BOOK_DOCUMENT_FORMAT_XHTML`）强制按独立标记文档解析 |

### 2. `OPEN.values[6]` 模式掩码

| 标志宏 | 掩码值 | 语义说明 |
| --- | --- | --- |
| `BOOK_DOCUMENT_SELECT_CHAPTER` | `1` | 选择指定 EPUB `spine` 或 TXT 源字节切片 |
| `BOOK_DOCUMENT_CONTEXT` | `2` | 额外输出目标锚点之前的上下文前文 |
| `BOOK_DOCUMENT_FULL_SOURCE` | `4` | 保留 TXT 源锚点并持续输出至文件末尾，不受前向切片截断 |
| `BOOK_DOCUMENT_NOTE` | `8` | 脚注/内联注释轻量查询模式（`OPEN.data` 传 `resource#fragment`，可在正文会话检查点插入执行，预算 ≤ `512 KiB`，不写缓存） |
| `BOOK_DOCUMENT_METADATA_ONLY` | `16` | 仅提取包元数据与声明封面，跳过正文与目录 |
| `BOOK_DOCUMENT_BODY_ONLY` | `32` | 仅解析目标章节正文（需配合 `SELECT_CHAPTER`，与 `NAV_ONLY` 互斥） |
| `BOOK_DOCUMENT_NAV_ONLY` | `64` | 仅补齐目录与章节声明，跳过已接收前缀 |
| `BOOK_DOCUMENT_FIRST_BODY` | `128` | 配合 `BODY_ONLY` 自动定位包声明的首个正文章节 |
| `BOOK_DOCUMENT_ENTRY_CACHE` | `256` | EPUB `BODY_ONLY` 入口缓存复用：`OPEN.data` 传入 `book_entry_t`，新解析入口经 `OUTPUT.flags = BOOK_DOCUMENT_ENTRY_OUTPUT`（`0x31454e54`）回传 |

### 3. `OUTPUT` 事件流与 `DONE` 结算

`OUTPUT` 记录采用小端 4 字节对齐编码，32 字节固定头为 8 个 `uint32_t`（`type, bytes, a, b, c, d, length1, length2`），字符串载荷为不带 `\0` 的 UTF-8。首包约 `2 KiB` 即时发出，后续按 `16 KiB` 缓冲容量、时间片或流结束刷出：

| 事件类型 | 标量字段与双载荷含义 |
| --- | --- |
| `TEXT = 1` | `a = BOOK_STYLE_*`，`payload1` = UTF-8 文本（≤ 1024 B），`payload2` = `epd_paragraph_style_t` |
| `PARAGRAPH = 2` | `payload2` = `epd_paragraph_style_t`（携带段落起止间距） |
| `ANCHOR = 3` | `a = level`，`b` = 是否有标题；`payload1 = id`，`payload2 = title` |
| `LINK = 4` | `a = begin`（`0`/`1`）；`payload1 = target` |
| `METADATA = 5`（`a = 0`） | `payload1` = 书名，`payload2` = 作者 |
| `METADATA = 5`（`a = 1`） | `b = spine`（无匹配时 `UINT32_MAX`），`c = level`，`d` = 总章数；`payload1` = 目标 ID，`payload2` = 目录标题 |
| `IMAGE_BEGIN = 6` | `a` = 图片序号（≥ 1），`b` = 宽，`c` = 高，`d = stride`，`payload1` = 资源 ID，`payload2` = `book_picture_layout_t` |
| `IMAGE_DATA = 7` | `a` = 图片序号，`b` = 起始行，`c` = 行数，`d = stride`（`(width + 1) / 2`）；`payload1` = 高半字节在左的 GRAY4 像素（`0` 黑、`15` 白，奇数宽行尾低半字节填白） |
| `IMAGE_END = 8` | `a` = 图片序号 |
| `CHAPTER = 9` | `a = spine`，`b` = 总数，`c` = 高 31 位章节字节数 + 位 0 `selected`，`d = book_format_t`；`payload1` = 稳定 ID，`payload2` = 标题或 `href` |
| `SOURCE_ANCHOR = 10` | `a = spine`（TXT 为 `UINT32_MAX`），`b` = 实际偏移，`c` = 请求偏移，`d` = `unit` 与标志位（`BEGIN=0x100`、`TARGET=0x200`、`END=0x400`、`CLAMPED=0x800`、`FRAGMENT=0x1000`、`TARGET_BEGIN=0x2000`）；`payload1` = 稳定 ID |
| `NOTE_END = 11` | `NOTE` 查询结束标记，`a` 指示内容是否发生截断 |

`DONE` 消息中：`values[1]` 为会话内存峰值，`values[4..7]` 依次返回选定 `spine`、实际 `target`、`unit` 与 `END` 下一偏移；若 `values[2] == BOOK_DOCUMENT_TIMING_MAGIC` 且 `values[3] == 48`，`path` 前 48 字节存放 `book_document_timing_t`。HCPU 会话负责在取消或关闭时统一回收仍打开的资源句柄。

## 四、内存硬配额、图像流与阶段剖析

### 1. 1 MiB 硬配额与插图容错

- **全包统一记账**：每会话默认及上限 **1 MiB**（计入 48 KiB fiber 栈、4 KiB 控制块预留、16 KiB 输出缓冲、解析器状态、受限流缓冲、`gray8`/`gray4` 图像工作区及分配器块头；跨核共享 pipe 缓冲由 HCPU 持有）。
- **流式图像与破损降级**：依赖 `epd/reader-image-svg` 按目标阅读区采样尺寸与剩余预算解码 PNG/JPEG/SVG；解码完毕后继续读完原始条目并核验容器完整性。若 ZIP/容器结构完好而单张图片编码不受支持或损坏，正文继续转换并替换为 `16 × 16` 缺图占位标记；若容器损坏、工作区 OOM 或被取消则终止转换并返回精确错误码。

### 2. 互斥阶段计时（`book_timing.c`）

转换器使用 ACPU `rt_tick_get()` 统计五类互斥耗时与进入次数，并在 `DONE` 消费处由 HCPU 输出单行 `[document] stages` 日志（格式 `ticks/calls`，附带 `acpu_hz`）：

| 阶段字段 | 统计口径 |
| --- | --- |
| `parse` | 格式识别、编码转换、XML/HTML/Markdown 解析、事件拼装及外围管理 |
| `inflate` | ZIP 条目解压/复制/CRC 校验，以及 MOBI 压缩记录的 LZ77/Huffman 解压 |
| `image` | 位图入口解码、缩放与 GRAY4 打包（已扣除底层 ZIP 读取与跨核等待） |
| `svg` | SVG DOM 解析、光栅化、内嵌位图解码与 GRAY4 打包（不与 `image` 重复累计） |
| `wait` | 资源读取、`OUTPUT` 刷出及主动让出期间的跨核挂起等待（不计入 ACPU 活动耗时合计） |

## 五、HCPU 宿主调度、缓存与清理契约

- **分片推进与挂起感知**：宿主工作线程每轮最多推进 8 次 pipe 交互（交互间检查 4 ms 时间片预算），前台新目标优先于邻章预取并可抢占取消未完成的旧会话。调用 `document_prefetch_enable(d, false)` 后仅按前台读取需求拉取；`epd_reader_suspended()` 为真时暂停转换、读取与预取，仅放行取消、关闭与已入队的持久化保存。
- **图像加载职责分离**：`document_image_load()` 直接从转换落盘产物读取打包好的原始 GRAY4 数据至 `document_picture_t`，不在 `document.c` 内二次启动转换或合成；显示缩放统一由 `reader_view.c` 在 HCPU 本地调用 `epd/reader-render` 完成。
- **双层索引与 `dc4` 元数据校验**：外层 index v3 采用 24 字节头，内层 index v2 与文档缓存帧 v3（`dc4` 前缀，上限 64 KiB、最多 512 项依赖）交由 ACPU `epd/reading-data` 校验结构与 FNV-1a；文件落盘每 4 KiB 释放一次存储锁，并在复核双卷代数与 TF 卡会话后调用 `storage_file_commit()` 原子替换。
- **阶段日志与安全停机**：文档生命周期日志按 `id` 关联 `convert_open`、`first_readable`、`convert_done`、`restore_done`、`flow`、`cleanup_pending`（`kind = 1` 表示待重试关闭的 pipe）、`cleanup_done` 与 `terminal`。`document_worker_shutdown()` 必须在全部文档会话与缓存计算客户端成功 `CLOSE` 后才返回（失败时以 250 ms 周期持续重试并记录 `shutdown_wait` / `shutdown_done`），杜绝将仍有远端引用的共享缓冲交回内存池。

## 六、编译清单与回归测试

### 1. 编译组成（`modules/books/compute.json`）

ACPU 组件共包含 **48** 个 C 翻译单元（清单同源于 `modules/books/compute/sources.py`），编译宏定义 `BOOK_FORMAT_ACPU` 与 `LIBXML_STATIC`（经过 SVG 调用链的 C 翻译单元必须启用 `-fexceptions`）：

- **核心与适配层**：`compute/book_compute.c`、`book_timing.c`、`book_fs_callbacks.c`、`book_compute_txt.c`、`book_compute_slice.c`、`book_compute_markup.c`、`book_compute_mobi.c`、`mobi_*.c`、`vendor_markup.c`、`vendor_xml_io.c`、`document_remote.c`；
- **格式与第三方库**：`formats/{formats,book_stream,book_xml,book_markup,book_markdown,book_epub,book_note}.c`、`third_party/miniz/miniz.c` 及裁剪后的 `third_party/libxml2/*.c`。
- **HCPU 轻量探测**：HCPU 仅编译 `formats/formats_info.c`（定义 `BOOK_FORMAT_TARGET`）提供无解析器依赖的格式识别接口。

### 2. 主机回归套件

```bash
python3 -B tests/reader_document_compute/run.py
python3 -B tests/reader_document_compute/fixture_regression_run.py
python3 -B tests/reader_document_compute/epub_body_nav_hcpu_run.py
python3 -B tests/reader_document_compute/epub_body_nav_remote_run.py
python3 -B tests/reader_document_compute/epub_large_run.py
python3 -B tests/reader_document_compute/epub_toc_budget_run.py
python3 -B tests/reader_document_compute/epub_toc_title_run.py
python3 -B tests/reader_document_compute/near_flow_run.py
python3 -B tests/reader_document_compute/nearby_requeue_run.py
python3 -B tests/reader_document_compute/restore_gate_run.py
python3 -B tests/reader_document_compute/worker_idle_run.py
```

其中 `run.py` 覆盖全格式转换、选章锚点、短读、取消、重入与逐分配点失败注入；其余脚本分别验证 HCPU `document.c` 的正文/目录分离调度、大书目录预算、邻页流式预排、队列重入、冷恢复门控与空闲 worker 回收。
