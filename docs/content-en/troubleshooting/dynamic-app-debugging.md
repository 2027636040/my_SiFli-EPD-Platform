---
title: "Crash Forensics & Symbolication"
description: "Archive release symbols (main.elf and .so.nostrip), capture live SF32LB57 SRAM/PSRAM dumps over J-Link, and symbolicate Dynamic App backtraces in GDB using load_bias."
---

# Crash Forensics & Symbolication

When a Dynamic App triggers a hard fault, hits an assertion, or hangs the system so that neither the serial console nor the Device Web Portal responds, capture a complete memory and register snapshot first, then reconstruct source-level call stacks offline in GDB using each module's relocation bias.

::: tip Triage the Failure Mode First
If the device is still responsive and you are only investigating an installer error or functional bug, start with `epd_dev.py logs` / `epd_dev.py diag` in [Daily Debugging & Build Variants](development-debugging.md). Perform the J-Link live crash capture on this page only when the device freezes, asserts, or reboots unexpectedly.
:::

## 1. Debug Artifacts That Must Be Archived per Release

Every Dynamic App build emits two ELF files: the stripped `<id>.so` packaged inside `.sap`, and `<id>.so.nostrip` retaining full DWARF debug symbols. Offline symbolication requires debug artifacts built from the **exact same build** currently running on the device:

| Artifact | Standalone `epd-app-sdk` Path | In-Tree Build Path |
| --- | --- | --- |
| Main firmware symbols | Archive `main.elf` alongside the matching firmware release bundle | `project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf` |
| Unstripped main module symbols | `<app-dir>/output/<id>.so.nostrip` | `modules/<id>/output/<id>.so.nostrip` |
| Unstripped private library symbols | `<app-dir>/output/<lib>.so.nostrip` | Corresponding private library `output/<lib>.so.nostrip` |
| Dynamic App package | `<app-dir>/output/<id>.sap` | `project/build_sf32lb57-epd-gyd7n6_hcpu/app-packages/<id>.sap` |

::: info Note on `RELEASE_SLIM=1` Firmware
`RELEASE_SLIM=1` strips HAL/LVGL assertion and log strings from the flashed binary, but the build directory's `main.elf` still retains full DWARF symbols — the offline J-Link/GDB symbolication workflow is identical.
:::

## 2. SF32LB57 Live Crash Capture (J-Link → GDB Core)

Once a crash occurs, **do not reset or reflash the device**. Save any existing serial log output first, then attach J-Link over SWD to dump HCPU registers, on-chip SRAM, and the full 16 MiB PSRAM.

1. Copy `SiFli-SDK/tools/AssertDump/sf32lb57x_psramless.jlink` into your working directory as `capture-57gy.jlink` (the default template dumps SRAM only).
2. Insert the following line immediately before `exit` so J-Link also dumps the full 16 MiB PSRAM (which holds relocated Dynamic App code segments, PSRAM heaps, and worker thread stacks):

```text
savebin psram.bin 0x60000000 0x1000000
```

3. From a terminal with `SiFli-SDK/export.ps1` activated and `JLink.exe` on `PATH`, run:

```powershell
sdk.py crash-dump capture-live --transport jlink --chip SF32LB57 --core hcpu `
  --script ./capture-57gy.jlink --output ./crash-57gy `
  --elf ./project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf

sdk.py crash-dump readcore --package ./crash-57gy `
  --elf ./project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf `
  --output ./crash-57gy/coredump.elf
```

Before converting or analyzing, verify that `./crash-57gy/sdk_manifest.json` is complete and that `psram.bin` is exactly `16,777,216` bytes, and archive the raw capture folder. SiFli-SDK also provides `sdk.py crash-dump analyze --package ./crash-57gy --elf ./project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf` for quick automated triage (`capture-live` also supports `--include-psram` / `--psram-size`).

## 3. Computing `load_bias` & Loading Dynamic Module Symbols

RT-Thread tracks every loaded dynamic module inside a global `rt_dlmodule` object list. For contiguous RAM module loading, the relocation bias is:

```text
load_bias = exec_mem_space - vstart_addr
```

Never run `addr2line` directly against `main.elf` for Dynamic App addresses — dynamic modules execute in relocated PSRAM address space and require adding `load_bias`.

Load `main.elf` and `coredump.elf` in GDB, then walk the module list read-only to inspect each module's addresses:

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

Compute `load_bias` from the printed `exec` and `vstart` values for the target app and any private shared libraries, then load each `.so.nostrip`:

```text
(gdb) add-symbol-file path/to/myapp.so.nostrip -o <myapp_load_bias>
(gdb) add-symbol-file path/to/mylib.so.nostrip -o <mylib_load_bias>
(gdb) info registers
(gdb) bt
(gdb) list *<fault_pc_address>
```

- When the target halted inside an exception spin loop, also inspect the SDK's `saved_stack_frame`, `saved_stack_pointer`, `saved_scb_reg`, and `error_reason`, comparing the assertion callsite against live CPU registers.
- If source paths differ between the build host and analysis machine, map them in GDB with `set substitute-path <build-path> <local-path>`.
- If you need per-section manual symbol offsets, inspect ELF section VMA addresses with `arm-none-eabi-readelf -SW <app>.so.nostrip` and add `load_bias` to each section.

## 4. Recovering the Device After Forensics

Once live capture and archiving are complete, if the faulty Dynamic App prevents booting to the home screen, follow [App Recovery Mode & Fault Isolation](recovery.md) to uninstall the offending package and restore normal operation.

## Related Documentation

- [Daily Debugging & Build Variants](development-debugging.md)
- [App Recovery Mode & Fault Isolation](recovery.md)
- [Troubleshooting & Installer Error Codes](troubleshooting.md)
