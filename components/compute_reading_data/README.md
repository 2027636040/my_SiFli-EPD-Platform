# 阅读数据校验组件（`epd/reading-data`）

`epd/reading-data`（协议版本 `1`）在 ACPU 上执行增量 FNV-1a 哈希、阅读排版索引（v2）校验与文档缓存元数据帧（v3 `dc4`）校验。HCPU 客户端仅负责打包分块输入与校验响应状态，不提供 HCPU 本地计算回退。

- **单步预算与取消粒度**：每个 `STEP` 最多处理 `min(step_limit, 4096)` 字节（推荐板级配置 `step_limit = 4096`、`step_shared = true`），ACPU 远端每处理 64 字节检查一次取消信号。
- **固定会话开销**：ACPU 会话仅维护定长解析状态；HCPU 客户端复用 4,160 字节输入缓冲与 32 字节输出缓冲。
- **构建分工**：由 [compute.json](compute.json) 分别声明 `hcpu_app`、`hcpu_firmware` 与 `acpu` 源文件（HCPU 不编入 `reading_data_remote.c`）；主固件通过 `RTM_EXPORT` 导出客户端符号，动态模块定义 `BUILD_DLMODULE` 消费固件符号。

## 一、增量文件签名（FNV-1a）

公共头文件为仓内组件头 [include/epd_reading_data.h](include/epd_reading_data.h)（供仓内模块通过 `CPPPATH` 引入 `components/compute_reading_data/include` 编译使用；该专用头未镜像进独立便携包 `epd-app-sdk`）。调用 `epd_reading_data_create()` 不会阻塞等待计算槽位；首次执行非空哈希时才通过可取消的 `epd_compute_open_wait()` 申请准入，同一客户端可连续处理多个存储分块直至显式关闭：

```c
#include <stdbool.h>
#include <stdint.h>
#include "epd_reading_data.h"
#include "services/storage_file.h"

typedef struct {
    epd_reading_data_t client; /* 由寿命长于单次调用的任务上下文持有，确保关闭重试不丢句柄 */
} book_sig_ctx_t;

static bool compute_book_signature(book_sig_ctx_t *ctx, const char *path, uint32_t *out_sig)
{
    if (!ctx->client &&
        epd_reading_data_create(EPD_COMPUTE_BACKGROUND, &ctx->client) != EPD_COMPUTE_OK) {
        return false;
    }
    /* 在开始哈希前可将 ctx->client 发布给任务取消持有者以便调用 epd_reading_data_cancel(ctx->client) */
    return storage_file_signature_with(path, out_sig,
                                       epd_reading_data_signature_update, ctx->client);
}

static bool close_book_sig_ctx(book_sig_ctx_t *ctx)
{
    /* 工作线程与取消调用方均退出后调用：成功时置空 ctx->client；传输忙失败时原样保留 ctx->client 供后续轮询重试 */
    return epd_reading_data_close(&ctx->client) == EPD_COMPUTE_OK;
}
```

### 接口与并发规则

- **签名回调兼容**：`epd_reading_data_signature_update(void *, const void *, size_t, uint32_t *)` 与 `storage_signature_update_t` 签名完全匹配。输入 `hash` 为上一段 FNV 种子，整次调用成功后才写回更新结果。
- **状态码入口与区间跳过**：`epd_reading_data_hash()` 返回 `epd_compute_status_t` 状态码；`epd_reading_data_hash_skip()` 支持跨 `STEP` 边界跳过一段连续字节区间（用于排除头部 `checksum` 字段自身）。
- **串行执行与粘性取消**：同一 `client` 须在单一工作线程串行调用；取消持有者可并发调用 `epd_reading_data_cancel(client)`（在准入排队、`OPEN` 交接与 `STEP` 阶段均生效且具粘性）。
- **用途调整与关闭契约**：`epd_reading_data_set_purpose()` 在不重新 `OPEN` 的前提下切换前后台优先级；`epd_reading_data_close(&client)` 成功时置空句柄（重复传入空句柄安全成功），若因传输忙失败则保留原句柄与共享缓冲供后续重试，**严禁提前释放**。

## 二、已持有其他计算会话时的防死锁规则

当调用方**已经持有一个活跃的 `epd/reader-document` 会话**并需要顺带计算依赖资源哈希时，**必须**使用非阻塞准入接口 `epd_reading_data_try_open(client)`，仅在返回 `EPD_COMPUTE_OK` 后执行哈希：

- **原因**：计算调度器队列头部可能正有一个独占请求在等待当前 `document` 会话释放；若此时阻塞调用 `open_wait`，将形成跨会话排队死锁。
- **降级处理**：`epd_reading_data_try_open()` 返回 `EPD_COMPUTE_BUSY` 时不会污染客户端错误状态；文档缓存层据此跳过本次可选持久化缓存写入，当前正文转换继续正常完成。
- **会话复用与短锁**：单次文件签名的所有读取块以及依赖观察期（`observe_end` 前）的多个资源共用同一 `data` 会话；大依赖载荷的哈希在 `storage_lock()` 之外执行，提交前再次复核资源版本号。

## 三、阅读排版索引校验（Reader Index v2）

`epd_reading_data_index_check(client, blob, bytes, &spec)` 在 ACPU 流式校验阅读器 v2 排版索引结构（所有字段均为小端 `uint32_t`）：

| 区域 | 结构与校验规则 |
| --- | --- |
| 头部（36 字节） | 核对 `epd_reading_index_spec_t` 指定的 `magic`、`version`、`layout`、`end`、`page_max`、`text_limit` 及全包 `checksum` |
| 分页游标表 | `count + 1` 项 `{record, byte}`，校验游标边界与严格单调递增关系（空文档允许 `complete`、`count = 1`、`end = 0` 的两个零游标） |
| 目录映射表 | `toc_count` 项 `{record, level}`，校验 `record` 范围与顺序 |

保存索引时以 `EPD_READING_DATA_FNV_SEED` 为初始种子，调用 `epd_reading_data_hash_skip(client, blob, bytes, offsetof(epd_reading_index_header_t, checksum), sizeof(uint32_t), &hash)` 计算校验值后再回填 `checksum`。

## 四、文档缓存元数据帧校验（Document Cache v3）

`epd_reading_data_cache_check(client, blob, bytes, &spec, &checksum)`（线协议操作码 `RD_CACHE_BEGIN = 4`、`RD_CACHE_DATA = 5`）流式校验 `dc4` 文档缓存 v3 元数据负载并返回自 `EPD_READING_DATA_FNV_SEED` 计算的 FNV-1a 校验值（调用失败时不修改 `checksum`）：

| 限制项 | 上限与规则 |
| --- | --- |
| 元数据总负载 / 依赖条数 | ≤ `64 KiB` / ≤ `512` 项 |
| `source` / `title` 定长字段 | ≤ `256` 字节 / ≤ `128` 字节（由 `spec` 指定数组容量与显式身份标志） |
| 单条依赖记录 | 5 个小端 `uint32_t` 字段 + 含 `\0` 终止符的相对路径（≤ `256` 字节），ACPU 校验总长、字段范围、字符串终止与合法路径段 |

### 诊断日志

索引校验（`epd_reading_data_index_check()`）与文档缓存元数据校验（`epd_reading_data_cache_check()`）完成后均输出单行汇总日志 `[reading-data] backend=ACPU op=...`（含 `payload` 字节数与对齐后的 `tx`/`rx` 字节数）。常规增量 FNV 默认静默以避免每 4 KiB 块触发串口同步输出；排障时定义编译宏 `EPD_READING_DATA_TRACE=1` 可开启逐次哈希跟踪。
