# 阅读字体计算组件（`epd/reader-font`）

`epd/reader-font`（协议版本 `3`）在 ACPU 上提供独立的阅读字体上下文、批量字符对字偶距测量与 8 位灰度（A8）字形栅格化。核心轮廓引擎基于仓库内 `SiFli-SDK/external/lvgl_v9/src/libs/tiny_ttf/stb_truetype_htcw.h` 独立裁剪封装，编译与运行均不依赖 LVGL：

- **支持格式**：带 `glyf` 轮廓表的静态 TrueType（`.ttf` / `.ttc`）及固件内置 FTZ1 压缩字体包，单文件上限 **32 MiB**；遇到 CFF 轮廓明确返回 `CRF_UNSUPPORTED_FONT`。
- **构建产物**：公共头文件为 [include/compute_reader_font.h](include/compute_reader_font.h)，线协议头为 [include/font_wire.h](include/font_wire.h)；ACPU 实现由 [compute.json](compute.json) 声明（`compute_reader_font.c`、`font_remote.c`、`font_ftz.c`、`font_inflate.c`，使用 `-O2` 编译并导出 `epd_reader_font_remote_ops`）。

## 一、纯算法接口契约

调用顺序遵循标准的生命周期模型（输入数组、结果数组与像素输出缓冲区始终由调用方持有）：

1. **`crf_config_init()`**：填充默认配置，调用方注入 `read_at`、`alloc`、`free` 与可选取消回调。
2. **`crf_create()`**：在配额内分配私有上下文、LRU 输入块缓存与 256 项字符对测量缓存。
3. **`crf_open()`**：绑定字体身份（`source_id`、`signature`、`generation`、`file_size`、`face_index`，由宿主内容提供方生成）并解析字体表目录；重新打开字体会清空上下文内全部私有缓存。
4. **`crf_batch()` / `crf_measure_pair()`**：单批最多处理 **1,024** 个 `crf_codepoint` 字符对（`render = 0` 仅测量度量，`render = 1` 同时输出 A8 位图）。
5. **`crf_destroy()`**：释放组件持有的全部内存。

### 并发、按需供数与取消语义

- **单上下文串行**：一个上下文绑定单一字体文件/`face_index`，字号与样式随批次传入；不同上下文的缓存、分配链和错误状态完全隔离，同一上下文禁止并发重入（否则返回 `CRF_BUSY`）。
- **4 KiB 对齐读取（`read_at`）**：每次读取请求按 4,096 字节块对齐（文件尾块按剩余字节请求），成功时必须填满请求长度。缺块时回调可挂起当前协作 fiber 等待宿主供数，恢复后原地续跑；若回调直接返回 `CRF_NEED_DATA`，本次调用立即退出并填写 `wait_offset` / `wait_length`。
- **协作式取消与字体撤销**：在流读取、缓存命中、内存分配、扫描行栅格化与样式后处理边界轮询取消回调；当外置字体文件被删除或拔卡撤销时，宿主必须取消关联作业（已命中的私有缓存不重复访问提供方，保持身份不变而篡改底层文件属于违规用法）。

## 二、字形样式与像素布局

### 样式结构（`crf_style`，8 字节）

- `size_px`：`1..256`（16 位 em 像素字号）；末尾 3 个保留字节必须为 `0`。
- `weight`：`0` 原始字重；`1` 相邻左像素取最大值加粗（非空字形 `advance + 1`）；`2` 半像素水平收细。
- `kerning`：`1` 结合下一码点计算字偶距（`advance = trunc(scale * (advance + kern) + 0.5)`，与 TinyTTF 一致）；`0` 仅取字形自身 `advance`。
- `oblique`：`1` 在字重处理后按行右移 `(box_h - 1 - row) / 4` 像素，`box_w` 与 `advance` 同步增加 `(box_h - 1) / 4`。

### 字形描述符（`crf_glyph`，44 字节）与输出前缀

- **几何与步幅**：`box_w` / `box_h` 含右、下各 1 像素抗锯齿边界，`ofs_x = x_min`、`ofs_y = -y_max`；行高与基线由 `crf_result.metrics.{line_height,base_line}` 给出。A8 像素按行排列（`0` 全透明、`255` 完全覆盖），`stride = align4(box_w)`，行尾填充字节清零。
- **特殊字符处理**：缺字标记为 `CRF_GLYPH_MISSING`（不回退 `.notdef`、不跨字体替换，单字缺失不视为整批失败）；控制字符（`< 0x20`、`U+200C`、`U+F8FF`）标记为 `CRF_GLYPH_CONTROL` 且尺寸为零；纯测量模式下 `bitmap_offset = CRF_NO_BITMAP`、`bitmap_size = 0`。
- **增量消费语义**：`completed` 与 `bitmap_bytes` 指示已有效提交的结果前缀；容量不足返回 `CRF_OUTPUT_FULL` 时，`required_bytes` 给出容纳当前字形所需的总像素字节数，调用方消费前缀后可从 `input + completed` 发起下一批（新批次 `bitmap_offset` 从 0 重新起算）。

## 三、内存配额与安全边界

| 层级 | 默认/上限配额 | 组成与约束细节 |
| --- | --- | --- |
| **纯算法层** | 默认 `256 KiB`（配置硬上限 `2 MiB`） | 含上下文、LRU 输入缓存（`1..64` 个 4 KiB 块，默认 `16 KiB`、上限 `256 KiB`）、组件分配头与全部 `stb_truetype` 临时分配；可通过 `crf_get_stats()` 查询当前值与峰值 |
| **单字形与轮廓复杂度** | 单字形 ≤ `512 × 512`（`256 KiB`） | 显式启用 `STBTT_MAX_GLYPH_*` 限制：最多 4,096 点、256 轮廓、8,192 顶点、16 层复合字形、256 子组件，流 `seek/read` 计数上限 1,048,576 |
| **内置 FTZ1 解压工作区** | 会话内扣除 `512 KiB` 块缓存 + `16 KiB` 输入缓冲 | `font_ftz.c` 维护 16×32 KiB（或 32×16 KiB）LRU 解压块缓存、块索引与 inflater，逐块校验 zlib/Adler32 与输出长度；外置原始 TTF 不分配此工作区 |
| **ACPU 远端会话** | 默认及上限 **`704 KiB` / 会话** | 先扣除远端状态（含 16 KiB OUTPUT 暂存、64 项输入与描述符）、16 KiB fiber 栈及 4 KiB fiber 控制块预留，余量交由纯算法层（平台为外置 TTF 配置 `256 KiB` 输入缓存，内置字体保持 `16 KiB`） |
| **HCPU 外置源块缓存** | 单源 ≤ `256 KiB`、全局 ≤ `512 KiB` | 按 4 KiB 分块独立计入 HCPU 侧预算（不占 ACPU 704 KiB 会话额度），ACPU 缺内存时宿主自动淘汰空闲远端字体源会话 |

## 四、状态码字典

| 状态码 | 触发条件与后续行为 |
| --- | --- |
| `CRF_INVALID_ARGUMENT` | 参数、Unicode 码点、样式字段或缓冲区容量不合法 |
| `CRF_NOT_OPEN` / `CRF_BUSY` | 上下文尚未成功 `crf_open()`，或同一上下文发生并发重入 |
| `CRF_NEED_DATA` | 同步 `read_at` 未即时供数；返回缺失区间，不自动重试 |
| `CRF_IO_ERROR` / `CRF_SHORT_READ` | 底层读取失败或返回字节数不足；当前算法上下文置为失效 |
| `CRF_STALE_SOURCE` | 字体身份失配或字体源被撤销（提供方返回该码时上下文失效） |
| `CRF_INVALID_FONT` / `CRF_UNSUPPORTED_FONT` | 字体表损坏，或使用了不受支持的 CFF 轮廓 / `cmap` 格式 |
| `CRF_NO_MEMORY` | 触及会话配额或分配失败；已分配的本批临时内存自动回滚，后续批次可重试 |
| `CRF_OUTPUT_FULL` | 描述符或 A8 缓冲区剩余空间不足；已提交前缀仍可正常消费 |
| `CRF_CANCELLED` | 取消回调或管道取消生效；未完成字形不提交 |
| `CRF_LIMIT` | 字形像素尺寸、复合层级或流读取次数超出安全上限 |

## 五、跨核 Pipe 线协议（v3）

线协议定义在 [include/font_wire.h](include/font_wire.h)，所有字段采用小端定宽整数，单包上限 `16 KiB`：

| 消息类型 | 结构布局 | 说明 |
| --- | --- | --- |
| `OPEN` | 56 字节 `epd_font_open_t` | 携带字体身份、非零 HCPU `handle`、配额参数、`source_bytes` 及可选内置 Flash 只读映射地址 `source_address`；成功打开后回传 `OPEN \| FINAL`（`request_id = 0`） |
| `COMMAND` | 52 字节 `epd_font_command_t` + ≤ 64 个 8 字节字符对 | 操作码为 `MEASURE`（`count = 0` 可单独获取行高与基线）、`RENDER` 或 `END`；携带非零 `request_id`、完整字体身份与样式 |
| `OUTPUT` | 88 字节 `epd_font_output_t` + `completed × 44` 字节描述符 + A8 像素区 | `bitmap_offset` 相对于包尾 A8 区起点；大批量自动拆分为多个 `OUTPUT` 包并以 `FINAL` 收尾（单字形不跨包拆分） |
| `READ` | `EPD_PIPE_READ` 请求/响应 | ACPU 缺块时挂起 fiber 请求源字节；SF32LB57 内置 FTZ 若在 `OPEN` 提供了合法 `source_address`，ACPU 直接经 `CBUS → SBUS` 地址映射零拷贝读取，无需逐块跨核请求 |

### 可选协议扩展（完全向后兼容 v3）

- **元数据块缓存提示（`EPD_FONT_READ_HINTS_MAGIC = 0x4d455441`）**：HCPU 在 `OPEN.message.values[7]` 宣告支持后，外置 TTF 的表目录读取请求会在 `values[7]` 附带 `EPD_FONT_READ_METADATA`（`1`），引导 HCPU 块缓存优先保留高频表头块。
- **批处理步进计时剖析（`EPD_FONT_STEP_PROFILE_MAGIC = 0x53545031`）**：HCPU 在 `OPEN.message.values[6]` 开启后，`FINAL OUTPUT` 在 `values[1]` 回显魔数并在 `path[0..31]` 写入 32 字节 `epd_font_step_wire_t`（含 `tick_hz`、`reads`、`idles`、`outputs`、`run_ticks` 与等待耗时）。

### 会话关闭与资源释放顺序

取消与销毁统一通过 `epd_compute_pipe_cancel()` / `epd_compute_pipe_shutdown()` 执行。远端 `close` 会唤醒挂起的 fiber 正常回收 `stb_truetype` 分配链，随后释放 fiber 与会话状态。**HCPU 调用方必须确认 `shutdown` 返回 `EPD_COMPUTE_OK`（句柄已置空）后才能释放底层字体文件句柄与共享缓冲区**；若因传输忙关闭失败，必须保留句柄与缓冲区供后续周期重试。
