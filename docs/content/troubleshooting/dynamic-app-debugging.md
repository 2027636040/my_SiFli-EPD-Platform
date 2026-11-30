---
title: "崩溃取证与符号还原"
description: "保留发布符号（main.elf 与 .so.nostrip），通过 J-Link 导出 SF32LB57 SRAM/PSRAM 现场并在 GDB 中按 load_bias 还原动态应用调用栈。"
---

# 崩溃取证与符号还原

当动态应用触发硬故障、断言或系统停止响应导致串口和 Portal 无法交互时，应先采集完整内存与寄存器现场，再在离线 GDB 中按模块装载偏移还原源码级调用栈。

::: tip 先区分故障类型
如果设备仍能正常响应、仅是安装报错或业务异常，优先使用 [日常调试与构建变体](development-debugging.md) 中的 `epd_dev.py logs` / `epd_dev.py diag`；仅在发生死机、断言或异常重启时执行本页的 J-Link 现场采集。
:::

## 一、必须随发布留存的调试文件

动态应用每次构建都会输出两个 ELF 文件：剥离调试信息打入 `.sap` 的 `<id>.so`，以及保留完整 DWARF 信息的 `<id>.so.nostrip`。离线还原必须使用与设备当前运行版本**完全一致**的配套产物：

| 文件 | 独立 `epd-app-sdk` 位置 | 仓内构建位置 |
| --- | --- | --- |
| 主固件符号 | 随对应固件发布包留存 `main.elf` | `project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf` |
| 主模块未剥离符号 | `<app-dir>/output/<id>.so.nostrip` | `modules/<id>/output/<id>.so.nostrip` |
| 私有库未剥离符号 | `<app-dir>/output/<lib>.so.nostrip` | 对应私有库 `output/<lib>.so.nostrip` |
| 应用安装包 | `<app-dir>/output/<id>.sap` | `project/build_sf32lb57-epd-gyd7n6_hcpu/app-packages/<id>.sap` |

::: note 关于 `RELEASE_SLIM=1` 固件
`RELEASE_SLIM=1` 裁剪了 HAL/LVGL 断言与日志字符串，但构建输出的 `main.elf` 仍包含完整调试符号，离线 J-Link/GDB 还原流程完全一致。
:::

## 二、SF32LB57 现场采集（J-Link → GDB Core）

触发故障后**不要复位或重新烧录**，先保存已有串口日志，再通过 SWD 连接 J-Link 导出 HCPU 寄存器、SRAM 与完整 16 MiB PSRAM。

1. 复制 SDK 提供的 `SiFli-SDK/tools/AssertDump/sf32lb57x_psramless.jlink` 为工作目录下的 `capture-57gy.jlink`（该默认脚本仅导出 SRAM）。
2. 在 `exit` 命令前追加一行以导出完整 16 MiB PSRAM（包含动态模块代码段、PSRAM 堆与工作线程栈）：

```text
savebin psram.bin 0x60000000 0x1000000
```

3. 在已激活 `SiFli-SDK/export.ps1` 且 `JLink.exe` 在 `PATH` 中的终端执行：

```powershell
sdk.py crash-dump capture-live --transport jlink --chip SF32LB57 --core hcpu `
  --script ./capture-57gy.jlink --output ./crash-57gy `
  --elf ./project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf

sdk.py crash-dump readcore --package ./crash-57gy `
  --elf ./project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf `
  --output ./crash-57gy/coredump.elf
```

转换前请核对 `./crash-57gy/sdk_manifest.json` 完整性及 `psram.bin` 大小是否为 `16,777,216` 字节，并保留原始采集目录。SDK 也提供 `sdk.py crash-dump analyze --package ./crash-57gy --elf ./project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf` 用于快速自动化基础分析（`capture-live` 另支持 `--include-psram` / `--psram-size` 选项）。

## 三、计算 `load_bias` 并加载动态模块符号

RT-Thread 将每个已加载动态模块记录在 `rt_dlmodule` 对象的全局链表中。连续 RAM 装载偏移计算公式为：

```text
load_bias = exec_mem_space - vstart_addr
```

切勿直接对动态应用地址使用主固件 `main.elf` 运行 `addr2line`（动态模块运行于重定位后的 PSRAM 地址空间，必须叠加 `load_bias`）。

在 GDB 中打开主固件与 core 文件，只读遍历模块链表获取偏移：

```text
arm-none-eabi-gdb ./project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf
(gdb) core-file ./crash-57gy/coredump.elf
(gdb) set $head = &rt_object_container[RT_Object_Info_Module].object_list
(gdb) set $node = $head->next
(gdb) while $node != $head
 >set $module = (struct rt_dlmodule *)((char *)$node - (unsigned long)&((struct rt_object *)0)->list)
 >printf "%.8s object=%p exec=%p vstart=0x%x\n", $module->parent.name, $module, $module->exec_mem_space, $module->vstart_addr
 >set $node = $node->next
 >end
```

根据输出的 `exec` 与 `vstart` 计算目标应用与私有库的 `load_bias`，再分别加载 `.so.nostrip`：

```text
(gdb) add-symbol-file path/to/myapp.so.nostrip -o <myapp的load_bias>
(gdb) add-symbol-file path/to/mylib.so.nostrip -o <mylib的load_bias>
(gdb) info registers
(gdb) bt
(gdb) list *<故障PC地址>
```

- 调试器停在等待循环时，请同时检查 SDK 保存的 `saved_stack_frame`、`saved_stack_pointer`、`saved_scb_reg` 与 `error_reason`，对比断言日志位置与当前寄存器。
- 若构建机与分析机源码目录不同，可在 GDB 中执行 `set substitute-path <原路径> <本机路径>`。
- 若需按节手工加载符号，先用 `arm-none-eabi-readelf -SW <app>.so.nostrip` 查看节地址，再分别加上 `load_bias`。

## 四、完成取证后恢复设备

现场采集与备份完成后，若故障应用阻碍正常进入桌面，请按 [应用恢复模式与故障隔离](recovery.md) 卸载异常应用并恢复系统。

## 相关文档

- [日常调试与构建变体](development-debugging.md)
- [应用恢复模式与故障隔离](recovery.md)
- [问题排查与安装错误码字典](troubleshooting.md)
