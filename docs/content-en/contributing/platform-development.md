---
title: "Extending Platform APIs & Exports"
description: "Add public RTM_EXPORT C APIs, maintain app_runtime_exports.c, enforce EPD_DEBUG_CONSOLE gating on MSH debug commands, and extend board support and heterogeneous compute components."
---

# Extending Platform APIs & Exports

Before extending the platform, determine which architectural layer owns the new capability:
1. **Single-app business logic**: Keep inside the Dynamic App directory itself;
2. **Reusable across multiple apps without exclusive hardware ownership or global state**: Implement as a shared source component under `modules/common/` compiled directly by each app's `SConscript`;
3. **Owns hardware peripherals, global runtime state, protected credentials, or cross-app coordination**: Implement inside `src/` and expose to Dynamic Apps via `RTM_EXPORT`.

## 1. Adding a Public Platform C API

When introducing a new public API under `src/ui/platform/`, `src/platform/`, or `src/services/`, complete all six steps together:

1. **Declare in a public header**: Document parameter contracts, return conventions, allowed calling context (UI thread vs. worker thread), and buffer ownership in the appropriate public `.h` file.
2. **Add `RTM_EXPORT`**: Export the function in its `.c` implementation file (`RTM_EXPORT(my_public_fn);`). Keep internal state and helpers `static` or inside private headers, and **never export internal Accounted Memory or trusted-settlement primitives** (preserving the `PRIVATE_MEMORY_IMPORTS` security boundary).
3. **Sync `app_profile.py`, Portable App SDK & API index configs**: Whenever you add a brand-new public `.h` file, register it in `public_interface_files()` inside [tools/app_profile.py](../../../tools/app_profile.py) (so `build_id` tracks public ABI changes), in `INCLUDE_TREES` / `EXTRA_HEADERS` inside [tools/build_app_sdk.py](../../../tools/build_app_sdk.py) (so it is packaged into the Portable App SDK `epd-app-sdk`), and in `HEADER_GROUPS` inside `docs/scripts/gen-api-index.mjs` (so it does not fall into an uncategorized group).
4. **Rebuild firmware & verify imports**: Rebuild main firmware, then validate caller apps using `tools/check_app_imports.py` (supports both `exports.json` and `main.elf`) or `tools/check_community_sap.py`.
5. **Refresh documentation & symbol index**: Document usage in the corresponding domain guide and run `node docs/scripts/gen-api-index.mjs` (or `npm run build` under `docs/`) to regenerate [Exported Symbols & Header Index](../reference/api-index.md).
6. **Add regression coverage**: Add host unit/integration tests under `tests/` or on-device hardware regression coverage for the new contract.

## 2. Maintaining the Zero-Bloat Runtime Export Table (`app_runtime_exports.c`)

For LVGL v9 public widgets, cJSON helpers, and safe libc/POSIX/math routines that are already linked into `main.elf`, the platform avoids maintaining scattered manual `RTM_EXPORT` macros. Instead, [tools/gen_platform_exports.py](../../../tools/gen_platform_exports.py) scans `main.elf` and regenerates [src/ui/platform/app_runtime_exports.c](../../../src/ui/platform/app_runtime_exports.c) automatically:

```powershell
# Preview added/retained symbol counts without modifying files
python tools/gen_platform_exports.py --dry-run

# Regenerate src/ui/platform/app_runtime_exports.c from main.elf
python tools/gen_platform_exports.py --elf project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf
```

The generator enforces a four-layer safety filter: it exports only functions and read-only widget class descriptors already linked into `main.elf` (**0 bytes** of added `.text` code), restricts candidates to non-private public headers, skips symbols already exported in other translation units to prevent duplicate definitions, and strictly blocks unsafe internal/allocator hooks (`_private`, `_internal`, `_malloc`, `_free`, `_driver_`, `cJSON_InitHooks`, etc.).

## 3. Mandatory Gating Rules for New MSH Debug Commands

To keep production firmware lean and avoid exposing low-level diagnostic hooks on end-user builds, **every new platform MSH debug or diagnostic command must be wrapped in the dual-macro guard**:

```c
#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>

static int my_diag_cmd(int argc, char **argv)
{
    /* Diagnostic implementation */
    return 0;
}
MSH_CMD_EXPORT(my_diag_cmd, show diagnostic snapshot);
#endif
```

You must also ensure the translation unit compiles cleanly with zero unused-function or unused-variable warnings both when `EPD_DEBUG_CONSOLE` is disabled (default `release`) and when `RT_USING_FINSH` is disabled (`RELEASE_SLIM=1`).

## 4. Extending Board Support & Heterogeneous Compute Components

### New Boards & E-Paper Display Bring-Up

- Board-specific pinmux, touch, frontlight, audio, and wireless settings live under `boards/<board>/`; memory and flash partition layouts live in `project/<board>/ptab.json`; panel drivers and waveforms live under `src/boards/`.
- When adapting a new e-paper panel, update resolution, tiled refresh scheduling, temperature sensor bindings, and waveform tables together, and verify `wave_table` plus `main:1`/`main:2`/`fs_root` budgets in `ptab.json`. See [Build Configuration & Partition Table](../build/build-configuration.md) for Kconfig merge rules.

### HCPU / ACPU Heterogeneous Compute Components

- Under the Multi-Core Heterogeneous Architecture (`HCPU` / `ACPU` / `LCPU`), participating compute components are registered in [project/compute-components.json](../../../project/compute-components.json), while per-board execution admission rules live in `project/<board>/compute.json` (for example, components awaiting hardware validation keep `validated: false` and `allow_unvalidated: false`).
- Each component declares its component name, wire-protocol version, public header, HCPU and ACPU source lists, and operation dispatch table inside its own `compute.json` (see `components/compute_pcm/compute.json` as a reference).
- Because HCPU and ACPU share the same physical partition map, bumping a compute wire-protocol version requires updating the component manifest, rebuilding both cores together (see [Firmware & App Build Guide](../build/building.md)), and updating the component's `README.md`.

## Related Documentation

- [SiFli-SDK Pinning & Board Bring-Up](sdk-board.md)
- [Contributing Guide](contributing.md)
- [Platform API Overview & Export Rules](../reference/api-reference.md)
