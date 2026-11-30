---
title: "扩展平台能力与导出规范"
description: "向平台新增 RTM 导出接口、维护 app_runtime_exports.c、遵守 EPD_DEBUG_CONSOLE 调试命令门控以及扩展板级与计算组件。"
---

# 扩展平台能力与导出规范

扩展平台前，请先判断目标能力应归属哪一层：
1. **单应用业务代码**：直接放在应用目录内；
2. **多应用复用但不依赖硬件独占或全局状态**：作为源码组件放在 `modules/common/`，随应用 `SConscript` 编译；
3. **涉及硬件资源、全局状态、安全凭据或跨应用协调**：在 `src/` 实现并通过 `RTM_EXPORT` 向动态应用公开。

## 一、新增平台公开 C 接口

以 `src/ui/platform/`、`src/platform/` 或 `src/services/` 新增接口为例，须按以下 6 步同步完成：

1. **声明公开头文件**：在对应公开头文件中明确参数、返回值、允许调用线程（UI 线程 / 工作线程）与内存所有权。
2. **添加 `RTM_EXPORT`**：在 `.c` 实现文件中导出目标函数（`RTM_EXPORT(my_public_fn);`）；内部状态与辅助函数保持 `static` 或留在内部头文件，**严禁导出内部内存记账/受信任作用域函数**（以免破坏 `PRIVATE_MEMORY_IMPORTS` 安全边界）。
3. **同步 `app_profile.py`、便携 SDK 与文档索引配置**：若新增了全新的公开 `.h` 文件，须同步将其加入 [tools/app_profile.py](../../../tools/app_profile.py) 的 `public_interface_files()`（确保 `build_id` 感知公共 ABI 变化）、[tools/build_app_sdk.py](../../../tools/build_app_sdk.py) 的 `INCLUDE_TREES` / `EXTRA_HEADERS`（确保打入便携 SDK），以及 `docs/scripts/gen-api-index.mjs` 的 `HEADER_GROUPS`（避免落入未分类分组）。
4. **重建固件并核验导入**：重建主固件后，用 `tools/check_app_imports.py`（支持 `exports.json` 与 `main.elf`）或 `tools/check_community_sap.py` 校验调用方应用。
5. **刷新文档与自动符号索引**：在对应专题指南补充用法；运行 `node docs/scripts/gen-api-index.mjs`（或在 `docs/` 执行 `npm run build`）自动更新 [导出符号与头文件索引](../reference/api-index.md)。
6. **补充回归测试**：为新增接口补充主机回归（`tests/`）或真机测试。

## 二、维护零膨胀运行库导出表（`app_runtime_exports.c`）

对于已经链接进主固件的 LVGL v9 公开控件、cJSON 助手和安全的 libc/POSIX/math 函数，平台不手工维护零散 `RTM_EXPORT`，而是通过 [tools/gen_platform_exports.py](../../../tools/gen_platform_exports.py) 扫描 `main.elf` 自动生成 [src/ui/platform/app_runtime_exports.c](../../../src/ui/platform/app_runtime_exports.c)：

```powershell
# 预览将新增/保留的导出数量（不改写文件）
python tools/gen_platform_exports.py --dry-run

# 重新生成 src/ui/platform/app_runtime_exports.c
python tools/gen_platform_exports.py --elf project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf
```

生成器自动执行四重安全过滤：仅导出已在 `main.elf` 中存在的函数/只读控件类（新增代码段体积为 **0 字节**）、仅限非私有公开头文件声明、自动跳过已在其他源文件导出的符号避免重复，以及严格过滤 `_private`/`_internal`/`_malloc`/`_free`/`_driver_`/`cJSON_InitHooks` 等危险符号。

## 三、新增 MSH 调试命令的强制门控规范

为控制发布版固件体积并避免向最终用户暴露底层调试入口，**所有新增的平台 MSH 调试/诊断命令必须包裹在双宏门控下**：

```c
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>

static int my_diag_cmd(int argc, char **argv)
{
    /* 诊断逻辑 */
    return 0;
}
MSH_CMD_EXPORT(my_diag_cmd, show diagnostic snapshot);
#endif
```

同时须确保在关闭 `EPD_DEBUG_CONSOLE`（默认 `release`）以及关闭 `RT_USING_FINSH`（`RELEASE_SLIM=1`）时，文件均无未使用变量/函数告警且可零错误通过编译。

## 四、扩展板级适配与计算组件

### 新板型与墨水屏适配

- 板级引脚、触摸、前光、音频与无线配置位于 `boards/<board>/`，内存分区表位于 `project/<board>/ptab.json`，屏驱与波形位于 `src/boards/`。
- 替换屏幕时需同步适配尺寸、分块刷新策略、温度传感器与波形文件，并校验 `ptab.json` 中 `wave_table` 与 `main:1`/`main:2`/`fs_root` 分区容量。配置合成规则见 [构建配置与分区表](../build/build-configuration.md)。

### HCPU / ACPU 异构计算组件

- 参与构建的计算组件清单位于 [project/compute-components.json](../../../project/compute-components.json)，目标板执行准入策略位于 `project/<board>/compute.json`（例如未完成硬件验收的组件保持 `validated: false`、`allow_unvalidated: false`）。
- 每个组件通过自有 `compute.json` 声明组件名、线协议版本、公开头文件、HCPU 与 ACPU 源文件列表以及操作表（参考 `components/compute_pcm/compute.json`）。
- HCPU 与 ACPU 共享同一分区表，修改计算线协议版本时须同步升级组件清单、重新编译双核产物（见 [固件与应用构建指南](../build/building.md)）并同步更新组件 `README.md`。

## 相关文档

- [SDK 配套与板级适配](sdk-board.md)
- [参与贡献指南](contributing.md)
- [平台接口总览与导出规则](../reference/api-reference.md)
- [ADR-007：便携式 App SDK 与 Stage B 预检](../architecture/decisions/007-portable-sdk-and-stage-b-preflight.md)
