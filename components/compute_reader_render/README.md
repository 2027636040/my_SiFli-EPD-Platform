# 阅读页面光栅合成组件（`epd/reader-render`）

`epd/reader-render`（内核与线结构版本 `RR_VERSION = 5`，组件注册版本 `EPD_READER_RENDER_VERSION = 4`）提供纯 **L8**（单字节 8 位灰度）页面帧合成能力，支持亮/暗背景初始化、A8 字形混合（黑墨/白墨/二值单色阈值）、GRAY4 图像直贴、无内循环除法的精确有理数 DDA 缩放以及实心/虚线矩形绘制。

- **HCPU 本地直调快路径**：在 SF32LB57 主固件构建中（`SOC_SF32LB57X && !BUILD_DLMODULE`），`hcpu_firmware` 直接编入 `render_kernel.c`（整文件 `-Oz`，4 个行级热点函数 `render_mono_row`、`render_l8_a8_row`、`render_gray4_row`、`render_row` 标注 `RR_HOT` 即 `-O2`）并在 HCPU 本地同步执行，消除单页 50 次以上的跨核 IPC 与缓存行同步，使单页光栅化耗时稳定在约 **15–25 ms**。
- **跨核协议兼容**：完整保留标准 `epd_compute` 的 `OPEN → STEP → CLOSE` 远端协议（每次 `STEP` 最多推进 32 行并逐行检查取消），供主机缓存一致性模拟与跨核验证使用。

## 一、文件分工与构建集成

| 文件 | 职责说明 |
| --- | --- |
| `include/reader_render.h` | 零平台依赖的 L8 帧结构、操作码、控制标志与纯像素内核接口（`RR_VERSION = 5`） |
| `include/render_wire.h` | 定宽小端 wire 结构（`rr_open_wire` 36 B / `rr_command_wire` 92 B）与 `epd_reader_render_remote_ops` 声明（`EPD_READER_RENDER_VERSION = 4`） |
| `include/epd_reader_render.h` | HCPU 工作线程同步客户端接口（含单命令、共享大图源与 A8 字形批次入口） |
| `render_kernel.c` | 直接读写借用 L8 帧缓冲的像素合成内核（HCPU 本地与 ACPU 远端共用） |
| `render_format.c` | 命令初始化、几何裁剪、参数边界校验与 32 字节对齐缓存同步窗口计算 |
| `render_remote.c` | ACPU 远端入口：`OPEN` 绑定帧缓冲，`STEP` 校验进度并推进最多 32 行 |
| `render_client.c` | HCPU 客户端：主固件路径本地直调 `rr_kernel_step()`；远端路径管理共享窗口、分步提交与粘性取消 |

`compute.json` 支持 `foreground` 与 `background` 两种调度用途：主固件导出客户端 API 与 `rr_command_init`；动态模块构建定义 `BUILD_DLMODULE` 直接链接固件导出符号。

## 二、目标帧格式、混合算法与标志位

### 1. 目标帧约束（`rr_frame`）

- **唯一合法像素格式**：`rr_frame.format` 必须显式设为 `RR_FORMAT_L8 = 1`（单字节不透明亮度，`0` 为纯黑、`255` 为纯白）；零值或其他枚举一律返回 `RR_INVALID` 拒绝。
- **几何与对齐**：宽高范围 `1..8192`，行步幅 `stride` 须满足 `stride % 4 == 0` 且 `stride >= width`（常用 `(width + 3) & ~3u`），总字节数 `stride * height <= 32 MiB`。底层共享缓冲须由 `epd_compute_buffer_alloc()` 分配（地址与容量均按 32 字节对齐）。

### 2. 源像素编码与混合公式

- **A8 字形源**：逐行 8 位覆盖率（`0` 全透明、`255` 完全覆盖），`src_stride >= src_width` 且 `src_stride * src_height <= 16 KiB`。默认以当前 L8 帧像素为底色按精确 8 位公式 `(t + (t >> 8)) >> 8`（其中 `t = old * (255 - a) + (white_ink ? 255 * a : 0) + 128`）混合；常规白底黑字路径内置 4 字节打包快跳全透明/全黑段。
- **GRAY4 图像源**：高半字节对应左像素（`0` 黑、`15` 白），乘以 `17` 映射为 8 位灰度写入 L8 目标。默认逐行排列（`src_stride >= ceil(src_width / 2)`）；携带 `RR_GRAY4_CONTIGUOUS` 时表示 `src_stride = 0` 的整图连续半字节打包（像素下标 `y * src_width + x`，与文档图像缓存布局一致）。

### 3. 命令控制标志（`rr_command.flags`）

| 标志宏 | 掩码值 | 适用命令与语义 |
| --- | --- | --- |
| `RR_A8_WHITE_BG` | `1` | `RR_BLIT_A8`：字形矩形内所有像素强制以纯白（`255`）作为底色混合 |
| `RR_GRAY4_CONTIGUOUS` | `2` | `RR_BLIT_GRAY4` / `RR_SCALE_GRAY4`：源图像采用整图连续半字节打包（允许 `src_stride = 0`） |
| `RR_A8_WHITE_INK` | `4` | `RR_BLIT_A8`：深色阅读模式下以白色墨迹（`255`）混合 A8 字形 |
| `RR_INIT_BLACK` | `8` | `RR_INIT`：以纯黑（`0x00`）清空整帧背景（含行尾填充字节） |
| `RR_FILL_DOTTED` | `16` | `RR_FILLRECT`：按虚线样式（每 8 像素绘制前 3 像素）填充目标矩形 |
| `RR_A8_MONO` | `32` | `RR_BLIT_A8`：二值单色阈值化（覆盖率 `>= 128` 直接写不透明墨色） |

## 三、操作码与状态机语义

调用 `rr_command_init(&cmd, operation, frame)` 初始化命令版本、结构体字节数（68 B）与默认全帧裁剪框；最终绘制区域取目标矩形、自定义 `clip_*` 与帧边界的交集：

| 操作码 | 编号 | 行为说明 |
| --- | --- | --- |
| `RR_INIT` | `1` | 按行初始化整帧字节（默认 `0xff` 白底，带 `RR_INIT_BLACK` 时为 `0x00` 黑底），忽略目标矩形与裁剪框 |
| `RR_BLIT_A8` | `2` | 从 A8 源左上角取 `width × height` 区域按覆盖率混合至目标位置（尺寸不得超过源宽高） |
| `RR_BLIT_GRAY4` | `3` | 从 GRAY4 源左上角取 `width × height` 区域按 8 位灰度写入 L8 目标 |
| `RR_FINISH` | `4` | 校验已完成 `RR_INIT` 并封存当前帧（本地模式同步执行目标帧 `mpu_dcache_clean()`）；封存后仅接受新一轮 `RR_INIT` |
| `RR_SCALE_GRAY4` | `5` | 将完整 GRAY4 源缩放到目标矩形，采用与 `floor((x - dst_x) * src_width / dst_width)` 逐位一致的有理数 DDA |
| `RR_FILLRECT` | `6` | 使用 `fill_l8`（`0..255`）填充目标矩形，用于绘制下划线、删除线或引导线 |
| `RR_BATCH_A8` | `7` | 远端模式专用的 A8 字形批处理操作码（单批最多 8 个高度 ≤ 64 行的字形，前 544 B 为 8 个命令槽） |

未定义标志位、源缓冲与目标帧地址重叠、长度失配、整数溢出或跨 `MORE` 修改命令参数均立即返回 `RR_INVALID`（或状态错 `RR_BAD_STATE`）；取消会使半成品帧进入不可提交状态（`poisoned`），须丢弃或通过新命令 ID 重新 `RR_INIT`。

## 四、客户端生命周期与使用模式

### 1. 固件本地模式 vs 远端管道模式

| 行为维度 | 固件本地模式（`SOC_SF32LB57X && !BUILD_DLMODULE`） | 远端计算模式（跨核 / 主机验证路径） |
| --- | --- | --- |
| **排队准入与取消** | `epd_reader_render_open_wait()` 经 `epd_compute_wait_begin_local()` 响应粘性取消，零 ACPU 占用 | 经公共调度器排队等待计算槽位，ACPU 会话状态固定 ≤ 256 字节 |
| **字形入队与刷新** | `epd_reader_render_a8_enqueue()` 零拷贝即时写入目标帧；`a8_flush()` 校验句柄与取消标志后直接返回 | 暂存至 16 KiB 共享输入缓冲（满批返回 `EPD_COMPUTE_MORE`），`a8_flush()` 以单次 `RR_BATCH_A8` 提交 |
| **大图共享源** | `epd_reader_render_command_shared()` 直接读取调用方共享缓冲（≤ 32 MiB） | 按当步采样行派生 32 字节对齐只读子窗口跨核交接，无需整图拷贝 |
| **会话关闭** | `epd_reader_render_shutdown(&render)` 立即释放客户端结构并置空句柄 | 先发取消再执行 `CLOSE`；若返回 `BUSY` 等错误则保留原句柄与帧缓冲供后续工作周期重试 |

### 2. 标准排队与取消时序

1. **发布等待句柄**：调用 `epd_compute_wait_create(&wait)` 并存入加锁任务状态，再在锁外调用 `epd_reader_render_open_wait(frame, format, purpose, wait, &render)`（取消持有者可随时调用粘性的 `epd_compute_wait_cancel(wait)`）。
2. **切换取消目标**：`open_wait` 成功返回后，在任务锁下将取消目标切换至 `render`（若此时任务已取消则立即调用 `epd_reader_render_cancel(render)`），待外部取消调用者全部退出后调用 `epd_compute_wait_destroy(wait)`。
3. **顺序绘制与刷批**：依次执行 `RR_INIT` → 字形/插图/矩形绘制（在插图、矩形、`RR_FINISH` 或让出线程前务必调用 `epd_reader_render_a8_flush()`，存在未刷字形时直接调单条 `epd_reader_render_command()` 会返回 `EPD_COMPUTE_BUSY`）→ `RR_FINISH`。
4. **安全释放帧缓冲**：`RR_FINISH` 成功后显示层即可只读消费完整像素，但**底层共享帧存储必须保留至 `epd_reader_render_shutdown(&render)` 返回 `EPD_COMPUTE_OK`（`render == NULL`）之后方可释放**。

## 五、显示管线衔接与回归验证

合成完毕的 L8 帧直接封装为 `lv_image_dsc_t`（`header.cf = LV_COLOR_FORMAT_L8`、`data_size = stride * height`）交由 `lv_image_set_src()` 零拷贝引用：

- 当页面无悬浮菜单/弹窗遮挡且面积 ≥ `200,000` 像素时，`epd_refresh.c` 的 `try_prepare_l8_bypass()` 直接将 L8 帧合并至墨水屏驱动 `mixed[]` 缓冲；
- 当存在叠加浮层时，自动走原生 L8 + EPIC Render-List 条带渲染路径。

### 主机回归命令

`tests/reader_render_compute/cache_run.py` 联合生产调度器、远端实现与三体（HCPU/共享 RAM/ACPU）缓存模型验证缓存行同步边界、并发取消及本地快路径（`--local`）：

```bash
python tests/reader_render_compute/cache_run.py
python tests/reader_render_compute/cache_run.py --local
```
