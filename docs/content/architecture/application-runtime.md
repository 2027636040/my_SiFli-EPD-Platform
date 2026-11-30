---
title: "应用运行时与安装事务"
---

# 应用运行时与安装事务

SiFli EPD Platform 的动态应用子系统基于 RT-Thread `dlmodule` 机制构建，但针对嵌入式设备的稳定性与版本演进需求，在之上补齐了 **ABI v2 兼容协议**、**零膨胀导出符号表**、**Stage B 流式安装预检**、**原子升级与跨卷数据恢复** 以及 **引用计数生命周期治理**。

## 动态模块与 ABI v2 兼容契约

动态应用编译为带重定位信息的 ARM32 ELF 共享模块（`.so`），与 `app.json`、图标、多语言文本和资源一起封装为 `.sap` 安装包。

### 导出符号边界与零代码膨胀

平台通过两类符号供动态应用在运行时动态链接：

1. **平台接口导出**：分布在 `src/` 与 `components/` 中的公开平台 API（共 439 个公开头文件导出符号，通过 `RTM_EXPORT` 注册，完整 `main.elf` 含 RT-Thread/SDK 总计 **1,570** 项）。
2. **标准运行库与图形库增量导出**：集中在 `src/ui/platform/app_runtime_exports.c`，由 `tools/gen_platform_exports.py` 维护，通过 `RTM_EXPORT` 增量导出 **486 个** LVGL v9、cJSON、libc、POSIX 与 libm 核心符号（另有常用核心 LVGL 与只读 cJSON 符号由 `epd_app.c` 等核心模块导出）。由于这些符号仅复用主固件已链接的函数地址表，不会产生额外的包装函数代码膨胀。

同时，为了防止动态应用篡改平台记账归属或绕过受信任作用域治理，构建期工具（`tools/check_app_imports.py`、`tools/check_community_sap.py`）与设备端 Stage B 预检均明令拦截 **32 个平台内部记账结算与受信任上下文原语**（`PRIVATE_MEMORY_IMPORTS`，如 `epd_memory_init`、`epd_memory_credit_*`、`epd_memory_*_trusted`、`epd_activity_work_*_trusted`、`rt_thread_mem_context_set`、`rt_memheap_owner_transfer*`）。未记账的标准 libc `malloc`/`free` 则不纳入固件导出表；应用大块业务缓冲应统一通过 `epd_app_alloc(..., EPD_APP_PSRAM)` 分配。

### 目标板匹配与 `build_id` 兼容策略

每个打包生成的 `.sap` 均由 `tools/package_app.py` 注入兼容元数据：

- **`abi`**：当前为 `2`，由平台固件 `EPD_APP_ABI` 校验。
- **`target`**：当前板型标识（如 `sf32lb57-epd-gyd7n6_hcpu`），由 `EPD_APP_TARGET` 严格比对，跨板型安装包在安装阶段即被拒绝（`wrong_target`）。
- **`build_id`**：由 `tools/app_profile.py` 对包含 `platform_commit`、`sdk_commit`、编译器与参数、`rtconfig.h`/`cconfig.h`、56 个公开 `.h` 及计算组件接口的完整 profile JSON 计算 SHA-256（同一提交下的 `release`、`DEBUG_CONSOLE=1` 与 `TEST_DEBUG=1` 共享同一 `build_id`，任意新提交会更新 `build_id`）。固件升级后存量 `.sap` 的兼容性由 **`abi == 2` + `target` 匹配 + Stage B 符号解析** 共同保证，不要求 `build_id` 逐字一致。

## 安装事务与 Stage B 流式预检

动态应用可通过设备端文件管理器、Web Portal 或 `epd_dev.py push` 安装与原地升级。为保证“升级失败不破坏现有可用版本”，安装器（`src/ui/platform/app_installer.c`、`app_package.c`、`app_sap.c`）将整个安装过程划分为严格的分阶段事务：

```text
[阶段 A：包格式与清单校验]
  1. 解析 .sap 头与条目清单，校验 SHA-256 摘要
  2. 解析 app.json：校验 app_id 合法性、abi == 2、target == EPD_APP_TARGET、同 ID 卷一致性
     （同一应用 ID 仅允许存在一份活动安装，禁止直接跨卷覆盖，切换卷须先卸载）
  3. 检查目标卷（/flash 或 /sdcard）可用空间与写权限
        │
        ▼
[阶段 B：流式 ELF32 符号与入口预检（旧版应用此时尚未停止！）]
  4. 以低内存流式方式扫描暂存 .so 中的 ELF32 节表（不把整块 .so 载入 RAM）
  5. 遍历 SHT_DYNSYM：核对必需导出入口 app_main、epd_app_info 及可选 epd_app_background
  6. 遍历 SHT_REL 重定位项（含 STB_WEAK 弱符号）：
       - 命中 32 个私有内存原语黑名单或固件 RTM 表无法解析 → 统一拒绝
         （reason_code = "missing_import"，并返回首个缺失/被拦截符号名 missing_symbol）
        │
        ▼ （只有阶段 A 与阶段 B 全部通过，才会触碰正在运行的旧版应用）
[阶段 C：停服、数据暂存与原子提交]
  7. 停止旧版后台服务与前台页面，等待模块引用计数归零并卸载旧 .so
  8. 准备数据暂存（stage_data()），随后将应用代码目录原子重命名发布（code_committed = true）
  9. 执行数据目录发布（publish_data()）；若收尾中途受阻，标记 data_pending_recovery
     供后续 recover_data() 续做
 10. 刷新应用注册表并发布结构化安装结果（reason_code / missing_symbol）
```

::: tip 为什么要在停用旧应用之前完成 ELF32 预检？
如果把符号校验推迟到运行期 `dlmodule_load()`，坏包会先覆盖掉原本正常的应用，直到用户点击图标时才发现闪退或符号缺失。Stage B 流式预检只需数 KiB 缓冲即可在磁盘文件上直接验证全部重定位依赖，把坏包彻底挡在安装提交门外。
:::

完整的 `reason_code` 状态码与 Portal 响应结构见 [SAP 安装包格式与预检](../reference/sap-format.md)、[设备 Portal HTTP API](../reference/portal-api.md) 与[问题排查与安装错误码字典](../troubleshooting/troubleshooting.md)。

## 模块生命周期与引用计数

动态应用加载后并非简单地“打开即载入、关闭即卸载”，而是由运行时通过**页面句柄 + 受管后台服务 + 文件交接会话**的联合引用计数控制卸载时机：

1. **页面启动与失败回退**：框架调用 `app_main()` 后进入标准 LVGL 页面生命周期（`ONSTART` → `ONRESUME` → `ONPAUSE` → `ONSTOP`）。若页面初始化阶段即失败退出，应用应在 `ONSTART` 返回前调用 `epd_app_page_start_failed()`，记录失败状态并触发页面回退（`gui_app_goback()`），借由退出流程回收模块引用计数，避免模块卡死在“已引用但无页面”的僵尸态。
2. **受管后台服务与 UI 分步**：应用通过导出 `epd_app_background`（运行时由 `app_service_start()` 拉起）注册后台工作线程，通过 `epd_service_ui_request()` 将状态更新安全投递到 UI 线程，绝不跨线程直接操作 LVGL 对象。
3. **文件关联与存储卷声明**：应用可在 `app.json` 声明 `file_extensions` 与可选 `file_volume`（`"flash"` 或 `"sdcard"`；不限卷时省略该字段），文件管理器据此筛选关联处理器并在打开文件时通过内容交接槽安全传入路径。
4. **有序退出协议**：卸载、更新或内存回收触发关闭时，运行时严格按以下顺序收敛：
   - 拒收新请求并通知业务取消
   - 触发服务 `flush()` 落盘关键状态或由平台捕获 `epd_checkpoint_*` 冷状态检查点
   - 回收后台线程、文件句柄、网络/计算会话
   - 销毁 UI 页面并等待引用计数归零
   - 经 `app_modules_process()` 排空冷状态/受管操作/资源所有者并执行 `cleanup_func` 后调用 `dlmodule_exit()` 释放代码段与模块堆

## 零常驻展示层（图标缓存、桌面小工具与休眠封面）

为避免桌面渲染和系统休眠时加载大量第三方 `.so`，平台在 `src/ui/platform/` 建立了三套与 `.so` 生命周期完全解耦的持久化展示子系统：

- **应用图标缓存（`app_icon_cache.c`）**：从 `app_catalog` 缓存各应用 `icon.ezip` 图像描述符，支持桌面零重复 I/O 渲染。
- **桌面小工具存储（`epd_widget_store.c` / `platform/epd_widget.h`）**：声明 `"widgets"` 的应用将结构化快照（`.wdat`）与可选 L8 缩略画布（`.wl8`，上限 32 KiB）持久化至 `/flash/system/widgets/<app>__<widget>.*`，配合单调递增版本号 `epd_widget_revision()` 驱动桌面直接渲染。
- **休眠封面协议（`epd_app_publish_cover_*` / `wallpaper.c`）**：声明 `"sleep_cover": true` 的应用在运行或后台更新时预发布图片、L8 缓冲或排版海报；进入休眠时由壁纸服务直接显示，全程无需加载应用 `.so`。

## 数据恢复与异常自愈

- **代码提交与数据收尾解耦**：应用安装器先执行 `stage_data()` 准备历史数据迁移（适用于旧卷残留数据的卸载重装场景），仅在原地更新或跨卷迁移时写入事务日志 `app-transaction.bin`，再原子发布代码目录（`code_committed = true`）并执行 `publish_data()`。若中途遇 TF 卡拔出或掉电，系统会保留恢复标记（`data_pending_recovery`），待存储卷重新就绪时由 `recover_data()` 自动完成数据续迁与清理。
- **恢复模式兜底**：若某个动态应用导致无法正常进入桌面，可通过调试串口执行 MSH 命令 `recovery on` 或烧录 `APP_RECOVERY=1` 固件进入[应用恢复模式](../troubleshooting/recovery.md)，跳过全部第三方应用加载并安全卸载故障包。

## 相关文档

- [应用生命周期与后台服务](../development/application-lifecycle.md)
- [SAP 安装包格式与预检](../reference/sap-format.md)
- [应用清单（app.json）](../reference/app-manifest.md)
- [ADR-004：动态应用模型](decisions/004-dynamic-application-model.md)
- [ADR-007：便携式 App SDK 与 Stage B 预检](decisions/007-portable-sdk-and-stage-b-preflight.md)
