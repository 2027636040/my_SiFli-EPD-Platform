# 阅读图片与 SVG 计算组件（`epd/reader-image` / `epd/reader-image-svg`）

`epd/reader-image` 与 `epd/reader-image-svg`（协议版本 `1`）为 ACPU 文档解析器提供同步位图解码、SVG 矢量光栅化与按行灰度合成能力：

- **双层库结构**：两个清单均声明 `acpu_library: true`（作为 ACPU 内部计算库链接，不单独暴露跨核 RPC 入口）。其中 `epd/reader-image` 提供纯 PNG/JPEG 解码与行级合成（`-O2` 编译），`epd/reader-image-svg` 依赖前者并集成 LVGL SVG 前端与 ThorVG 软件光栅化器（`-Oz` 编译）。
- **确定性 OOM 异常恢复**：SVG 解码链路在分配失败时通过 C++ 异常展开（`ri_svg_oom`）、单次事务分配域整体回收与 ThorVG 静态状态复位安全退出，返回 `RI_NOMEM` 后同一进程可立即继续处理后续图片。

## 一、公开接口与资源回调契约

公共头文件位于 `include/reader_image.h`：

| 接口 | 功能说明 |
| --- | --- |
| `ri_decode()` | 按文件头签名识别并流式解码 PNG / JPEG，等比缩小至目标尺寸，输出白底紧凑 `gray8` 位图 |
| `ri_svg_init()` / `ri_svg_shutdown()` | 初始化与关闭串行 SVG 后端（每次解码独立建立并销毁解析状态） |
| `ri_svg_decode()` | 解析并光栅化 SVG（含嵌图），结合实时剩余配额动态裁剪画布尺寸，输出 `gray8` 位图 |
| `ri_bitmap_release()` | 通过分配时记录的回调在 ACPU 释放解码输出位图 |
| `ri_blit()` | 将 `gray8` 图像或 `A8` 字形按指定行批次混合至 `gray8` 页面，支持裁剪、负坐标与独立 `stride` |

### 回调、配额与并发规则

- **按需字节读取（`ri_io.read`）**：`read(user, resource, offset, dst, capacity, actual)` 单次请求不超过 `4,096` 字节并允许短读；当 `dst = NULL`、`capacity = 0`、`offset = 0` 时查询资源总字节数。SVG 内部引用路径（`href`）原样交回同一回调由宿主解析。回调可在缺块时挂起协作 fiber 并在供数后恢复。
- **双通道记账分配器**：`alloc` / `free` 管理解码工作区；可选成对设置的 `output_alloc` / `output_free` 管理最终 `gray8` 输出与嵌图暂存（满足 `max_align_t` 对齐并计入所有权头）。
- **实时剩余预算查询（`available`）**：可选回调 `available(user)` 返回扣除 fiber 栈、控制块、输入缓存与既有对象后的文档会话剩余配额，辅助 SVG 与渐进 JPEG 提前估算可行分辨率；硬上限仍由 `alloc` / `output_alloc` 强制把关。
- **串行执行与取消**：全库要求单一串行执行者（挂起期间重入返回 `RI_BUSY`）；在流读取、PNG 扫描行、JPEG 输出块、SVG 阶段边界与 `ri_blit` 行间轮询 `cancel` 回调。

## 二、图像格式支持矩阵与限制

HCPU 仅负责底层文件存储访问与最终屏幕提交；所有图像/矢量解码均在 ACPU 独立完成，不调用任何 HCPU UI 运行时接口：

| 格式 | 解码后端与支持特性 | 安全上限与降级规则 |
| --- | --- | --- |
| **PNG** | `libpng` + `zlib` 回调流式解码：支持 RGBA、调色板透明、1/2/4/8/16 位灰度、灰度 Alpha、`tRNS` 与 Adam7 隔行扫描 | 仅重放 8 字节签名探测头，大体积输入不会仅因文件总长超 1 MiB 被拒 |
| **基线 JPEG** | `TJpgDec`（符号隔离为 `ri_jd_*`）：支持软件灰度直出及 `1/2`、`1/4`、`1/8` 硬件友好的整数缩采样 | 流式分块读取，低内存开销 |
| **渐进 / CMYK JPEG** | `stb_image`（`STBI_ONLY_JPEG`、`STBI_NO_STDIO`） | 头部重放缓存 ≤ `64 KiB`，源维度 ≤ `2048`，源总像素 ≤ `1,048,576`；当整帧像素/系数平面超出剩余配额且存在合法 EXIF `IFD1` 基线缩略图时，自动降级流式解码该真实缩略图，否则返回 `RI_NOMEM` |
| **SVG** | LVGL 9 SVG 解析器 + ThorVG 软件光栅化：支持路径、矩阵变换、百分比根视口、线性/径向渐变、虚线描边及 PNG/JPEG 嵌图 | 文本 ≤ `256 KiB`、节点 ≤ `256`、嵌套深度 ≤ `32`、路径属性总长 ≤ `32 KiB`、输出上限 `684 × 1216`；不支持 `<text>`、嵌套 `<svg>`、`style`、`clip-path`、`mask`、`filter`（返回 `RI_UNSUPPORTED`） |

## 三、SVG 异常展开与内存安全机制

1. **所有权链与单次事务回收**：`image_api.c` 记录单次 SVG 解码期间的全部动态分配；一旦某次分配返回 `NULL`，立即在解引用前抛出 `ri_svg_oom`，由 `svg_transaction.cpp` 捕获后统一按分配链释放全部残缺对象，并复位 ThorVG 加载器、渲染器池、调度器及私有 `lv_global` 状态。
2. **预留异常槽位**：进入 SVG 分配域前预先通过调用方分配器保留 `1,024` 字节异常存储（不借用系统全局应急池），预留失败直接返回 `RI_NOMEM`。
3. **编译与链接铁律**：经过 SVG 调用链的所有 C 与 C++ 翻译单元必须启用 `-fexceptions`（C++ 使用 C++14 + `-fno-rtti`），链接 `libstdc++`、`libm`、`libgcc` 与 `newlib` 并保留 `.ARM.extab` / `.ARM.exidx` 段；编译期通过 `__EXCEPTIONS` 静态断言拦截错误编译参数。
4. **数值边界防护**：进入数值转换前限制有效整数位 ≤ 18、指数绝对值 ≤ 38（超限返回 `RI_INVALID`），并使用 ThorVG `strToFloat` 避免 `newlib` `strtof` 的大整数堆分配。

## 四、配额实测基线与体积开销

### 1. 文档会话（1 MiB 硬配额）实测峰值

以下为扣除 68 KiB 固定开销（48 KiB fiber 栈 + 4 KiB 控制块 + 16 KiB 输入/输出缓冲）后的单次解码峰值基线：

| 测试输入与条件 | 会话总配额 | 解码结果 | 分配峰值 |
| --- | ---: | --- | ---: |
| `684 × 1216` 矩形 SVG（开启 `available`） | `1 MiB` | 成功输出 `319 × 567` | `980,368 B` |
| 同图（未提供 `available`） | `1 MiB` | `RI_NOMEM`，输出安全清空 | `79,583 B` |
| 10 组曲线/虚线复杂 SVG | `512 KiB` | `RI_NOMEM`，同进程可立即继续解码 | `521,994 B` |
| 同一复杂曲线图（随后显式改用 `216 × 384` 可成功） | `1 MiB` | `RI_NOMEM`，不隐式自动缩图重试 | `1,045,911 B` |

> **大幅渐进 JPEG 工作集边界**：`stb_image` 解码渐进 JPEG 需同时驻留整帧像素平面与 `short` 离散余弦系数平面（例如 `684 × 1216` 灰度渐进图仅两平面即约 `2.39 MiB`），因此大幅无缩略图渐进 JPEG 在 `1–2 MiB` 会话配额下会安全返回 `RI_NOMEM`，常规 PNG、基线 JPEG 与小幅渐进 JPEG 不受影响。

### 2. ARM Cortex-M33 代码体积基线

`epd/reader-image` 含 22 个 C 源文件，`epd/reader-image-svg` 额外增加 62 个 C/C++ 源文件（合计 84 个翻译单元，使用本地 `reader_image_lv_conf.h` 仅保留 `ARGB8888` 软件绘制路径并裁剪 Lottie 等冗余加载器）：

| 独立链接范围（GCC 14.2.1 Cortex-M33 hard-float） | `.text` | `.data` | `.bss` | `text + data` |
| --- | ---: | ---: | ---: | ---: |
| 纯位图（`epd/reader-image`：PNG + JPEG + `ri_blit`） | `56,508` | `1,368` | `392` | `57,876 B` |
| 位图 + SVG（`epd/reader-image-svg` 完整清单） | `188,532` | `2,104` | `976` | `190,636 B` |

## 五、构建与回归验证

组件随 ACPU 固件目标自动参与构建（见 [project/compute-components.json](../../project/compute-components.json)）；流式图片解码、OOM 恢复、取消语义与容器完整性检查通过整机固件构建及文档计算回归套件联合验证：

```bash
python3 -B tests/reader_document_compute/run.py
python3 -B tests/reader_document_compute/fixture_regression_run.py
```
