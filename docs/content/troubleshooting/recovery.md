---
title: "应用恢复模式与故障隔离"
description: "在故障动态应用阻碍正常进入桌面时，通过控制台恢复开关或 APP_RECOVERY=1 恢复固件跳过动态加载并安全卸载异常包。"
---

# 应用恢复模式与故障隔离

应用恢复模式用于在某个动态应用（尤其是开机自启的后台应用）导致系统反复异常时，临时禁止全部动态应用装载，让用户直接进入固件内置的“设置 → 应用与存储 → 应用卸载”（子页标题“应用管理”）卸载问题应用，同时完整保留用户数据与系统配置。

::: info 区分“应用恢复模式”与“固件更新（DFU）”
- **应用恢复模式（本页）**：阻止 `.sap` 动态应用加载，不刷写分区，用于卸载故障动态应用。
- **固件更新（TF 卡 DFU）**：通过“设置 → 固件更新”刷写新的平台固件包，见 [固件与应用构建指南](../build/building.md#四打包-tf-卡-dfu-更新包)。
:::

恢复模式在 `app_module_open()` 之前拦截全部动态入口与后台扫描，因此不会执行问题模块的 `module_init`、`app_main` 或 `epd_app_background`。

## 方式一：通过调试控制台切换恢复开关（需 `DEBUG_CONSOLE=1` / `TEST_DEBUG=1`）

::: warning 构建变体前提
`recovery` MSH 命令受 `#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)` 门控。**默认 `release` 与 `RELEASE_SLIM=1` 固件不包含该命令**；若设备运行的是发布版固件，请直接使用下文的“方式二：`APP_RECOVERY=1` 恢复固件”。
:::

在搭载 `TEST_DEBUG=1` 或 `DEBUG_CONSOLE=1` 固件的设备串口（`1000000 8N1`）执行：

```text
recovery status   # 查看本次与下次启动模式
recovery on       # 设置下次启动进入应用恢复模式
recovery off      # 恢复下次启动正常加载动态应用
```

操作步骤：
1. 执行 `recovery on` 并确认保存成功，然后手动重启设备。
2. 设备启动后自动进入内置设置页，前往 **“设置 → 应用与存储 → 应用卸载”**（子页标题“应用管理”）移除问题应用。
3. 在串口执行 `recovery off` 并再次重启，恢复正常桌面与动态应用加载。

### 持久化开关与状态字段说明

- 开关记录保存在 `/flash/system/recovery.bin`（带 CRC32 校验，采用原子替换保存），独立于应用数据。
- `recovery status` 字段含义：`current`（本次启动模式）、`next`（持久化下次启动模式）、`forced=1`（当前为强制恢复固件）、`load_result`（开机读取结果）。
- 模式仅在开机初始化时生效，运行期间执行 `on`/`off` 不会强行中止已运行的页面或服务。若 `/flash/system/recovery.bin` 损坏或无法读取，固件将安全降级为保持恢复模式。

## 方式二：刷入 `APP_RECOVERY=1` 恢复固件（适用所有变体及开机秒崩场景）

如果问题后台应用在启动瞬间崩溃来不及输入串口命令，或者设备运行的是无 `recovery` 命令的 `release` / `RELEASE_SLIM=1` 固件，可编译并刷入强制恢复固件：

1. 在平台源码根目录激活 SDK 后编译恢复固件（不带 `STORAGE_IMAGE=1`）：

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards APP_RECOVERY=1 -j8
```

2. 烧录恢复固件（**仅更新固件分区，绝不烧录 `fs_root.bin`**，以完整保留内部文件系统、配置与数据）。
3. 设备启动进入内置设置页后，卸载故障动态应用。
4. 去掉 `APP_RECOVERY=1` 重新编译（或刷回原正式发布固件的保数据配置 `sftool_param_preserve_data.json`），重启即可恢复正常使用。

::: tip 注意持久化开关状态
`APP_RECOVERY=1` 不会改写 `/flash/system/recovery.bin`。如果你此前通过调试控制台执行过 `recovery on`，刷回普通固件前或刷回后记得执行 `recovery off` 以解除持久开关。
:::

## 相关文档

- [崩溃取证与符号还原](dynamic-app-debugging.md)
- [日常调试与构建变体](development-debugging.md)
- [应用运行时与安装事务](../architecture/application-runtime.md)
