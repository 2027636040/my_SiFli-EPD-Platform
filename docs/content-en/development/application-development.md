---
title: "Project Structure & Workflow"
description: "Compare the standalone epd-app-sdk and in-tree development workflows, and master project directory conventions, the public header map, IDE code completion, symbol export verification, and ABI compatibility rules."
---

# Project Structure & Workflow

Dynamic Apps are independently built, packaged, installed, and updated native ARM32 shared modules decoupled from the platform firmware through **ABI v2** and the `RTM_EXPORT` symbol table.

## 1. Choosing a Development Workflow

| Dimension | Portable App SDK (`epd-app-sdk`, Recommended) | Full-Repo In-Tree (`modules/<id>/`) |
| --- | --- | --- |
| Target audience | Third-party and community Dynamic App developers | Platform maintainers, developers co-designing firmware APIs or sharing `modules/common/` source helpers |
| Requires building main firmware? | **No** (bundles `firmware/exports.json` and public headers) | Yes—build the main firmware once first to produce `main.elf` |
| Project location constraints | Any directory on your computer, including paths with spaces | Must reside at `modules/<id>/` (directory name must match `id`) |
| Primary toolchain | `tools/epd_dev.py` (`init` / `check` / `build` / `push` / `logs` / `diag`) | `scons -C modules APPS=<id>` or `epd_dev.py` |
| IDE code completion | `epd_dev.py build --compile-commands` generates `compile_commands.json` automatically | Supports `--compile-commands` identically |

### Common `epd_dev.py` Quick Reference

```powershell
# 1. Scaffold from a template (hello / cfgdemo / managed / ai)
python tools/epd_dev.py init myapp --template hello --dir "C:/work/my app"

# 2. Statically validate app.json, i18n, exports.map, and compiled .so symbol imports
python tools/epd_dev.py check --dir "C:/work/my app"

# 3. Compile, convert icon, verify imports, package .sap, and emit clangd compile_commands.json
python tools/epd_dev.py build --dir "C:/work/my app" --compile-commands

# 4. Zero-toolchain offline verification (ideal for CI and community package distribution)
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports firmware/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu

# 5. Install wirelessly via Device Web Portal and inspect live device status
python tools/epd_dev.py push "C:/work/my app/output/myapp.sap" --host 192.168.169.1 --volume sd --user admin
python tools/epd_dev.py device-info --host 192.168.169.1 --user admin
```

### In-Tree Build Commands (Requires Building Main Firmware First)

```powershell
# 1. Build the main firmware once first (note --board_search_path)
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards -j8

# 2. Compile specific Dynamic Apps individually (outputs to project/build_<board>/app-packages/<id>.sap)
scons -C modules APPS=hello,notes -j8
```

## 2. Standard App Project Structure

| File / Directory | Required | Role |
| --- | --- | --- |
| `app.json` | Yes | App identity, versioning, localized names, and declarations for background service, settings, lock screen, sleep cover (`sleep_cover`), home widgets (`widgets`), and file associations (see [App Manifest](../reference/app-manifest.md)). |
| `exports.map` | Yes | GNU `ld` version script restricting global exports strictly to `app_main`, `epd_app_info`, optional `epd_app_background`, and `module_init`/`module_cleanup`. |
| `SConstruct` / `SConscript` / `rtconfig.py` | Yes | Build entry scripts; `epd_dev.py init` generates a portable `SConstruct` compatible with both `EPD_SDK` and in-tree builds. |
| `i18n/strings.json` | Recommended | Bilingual Chinese/English UI string catalog compiled into `output/i18n/epd_strings.h` at build time (see [Multilingual Localization](multilingual.md)). |
| `assets/icon.png` | Recommended | Home launcher icon converted automatically into `icon.ezip` via SDK `ezip.exe` during packaging; extra files under `assets/` and `res/` are merged into `res/` inside the package. |
| `*.c` / `*.h` | Yes | Page UI, Managed Background Service, and business logic sources. |

### App ID Rules

- Must match `^[a-z0-9_]{1,7}$` (1–7 lowercase ASCII letters, digits, or underscores).
- Reserved identifiers are prohibited: `all`, `none`, `Main`, `settings`, `files`, `portal`, and all built-in system page IDs.
- The `id` in `app.json`, `EPD_APP_DEFINE("<id>")`, and the primary ELF module `<id>.so` must match identically.

## 3. Public Headers & Exported Symbol Boundary

The build system automatically adds the public header directories to the compiler include path (sourced from `src/` and `components/` in-tree, or `<sdk>/include/` in the Portable App SDK):

| Header | Primary Capabilities |
| --- | --- |
| `platform/epd_app.h` | Page declarations, standard widgets, toasts, 42 Hz animations, sleep covers, display refresh, hardware keys, and UI scaling (automatically includes `epd_ui_scale.h`, `epd_memory.h`, `epd_widget.h`, `app_background.h`, `epd_operation*.h`, `epd_resource*.h`, and `epd_cold_*.h`) |
| `platform/epd_widget.h` | Home widget snapshots and `L8` canvas publishing (`epd_widget_publish` / `publish_canvas` / `clear`) |
| `platform/epd_keyboard.h` | Global Chinese Pinyin, English, and voice-input on-screen keyboard |
| `platform/epd_i18n.h` / `platform/epd_locale.h` | `epd_get_str()` lookup and dynamic locale revision queries |
| `platform/epd_app_font.h` / `platform/epd_reader_font.h` / `platform/app_image.h` / `platform/epd_image.h` | Reader fonts, shared EZIP images, and hardware JPEG/EPIC/EZIP acceleration |
| `platform/epd_system.h` / `platform/epd_sound.h` / `platform/epd_lock.h` / `services/frontlight.h` / `ui_settings.h` | System notifications, media sessions, volume and alert tones, frontlight control, Dynamic Lock Screens, and UI settings queries |
| `platform/epd_file_picker.h` / `platform/epd_date_picker.h` / `platform/epd_calendar.h` / `platform/epd_reminder.h` | System file picker, date picker, lunar/solar calendar math, and persistent reminders |
| `platform/epd_ai.h` / `platform/epd_speech.h` / `platform/epd_record.h` / `platform/epd_pcm_output.h` / `platform/epd_tls_config.h` | Platform-managed AI (device-managed credentials; the app stores no API key), online ASR/TTS, audio recording, PCM playback, and TLS clock configuration |
| `platform/epd_activity_work.h` / `platform/epd_compute.h` / `platform/epd_render_profile.h` | Heavy-task resource admission, cross-core compute client, and render timing profiling |
| `platform/app_content.h` / `platform/epd_app_library.h` | File-open content handoff and private companion library (`codecs/<lib>.so`) loading |
| `services/app_service.h` | Managed Background Services, event waiting, Sleep Locks, and Content Board digest publishing |
| `services/storage.h` / `services/storage_file.h` | Storage volume queries, app directory resolution, atomic file commits, and structured record I/O |
| `services/net/network.h` / `services/system_time.h` | Unified network reachability state and system time formatting |

### Runtime Auto-Exports & Binary Compatibility Rules

1. **Incremental runtime exports**: `RTMSymTab` in the main firmware `main.elf` aggregates core platform APIs and RT-Thread/SDK symbols, while [app_runtime_exports.c](../../../src/ui/platform/app_runtime_exports.c) incrementally exports LVGL v9 widget/drawing APIs, read-only cJSON helpers, and libc/POSIX/math functions with zero code bloat (for live export counts and the complete symbol catalog, see the [Exported Symbols & Header Index](../reference/api-index.md) and `epd-app-sdk/firmware/exports.json`).
2. **`build_id` provenance & cross-version compatibility**: [tools/app_profile.py](../../../tools/app_profile.py) computes `build_id` across a full profile covering `platform_commit`, `sdk_commit`, compiler version and flags, `rtconfig.h`/`cconfig.h`, `56` public `.h` headers, and cross-core compute interfaces (`release`, `DEBUG_CONSOLE=1`, and `TEST_DEBUG=1` built from the same commit share an identical `build_id`). Across firmware upgrades, binary compatibility of existing `.sap` packages is governed by `abi == 2`, `target` verification, and Stage B symbol resolution—an exact `build_id` match is not required.
3. **Three-tier symbol safety defense**:
   - **Build time**: `epd_dev.py build` / `tools/check_app_imports.py` checks imports against `exports.json` (or `main.elf`), blocking both unexported symbols and `32` internal platform accounting-settlement and trusted-context primitives;
   - **Offline / CI time**: `tools/check_community_sap.py` runs equivalent verification without requiring an ARM toolchain;
   - **Install time**: Before stopping an existing version of an app, the on-device installer verifies `target` and runs **Stage B Streaming Preflight** (covering every undefined ELF32 relocation, including `STB_WEAK`), rejecting incompatible packages immediately with `wrong_target` or `missing_import` + `missing_symbol`.

## 4. Packages, Storage & Debug Symbols

- **Dual-volume path resolution**: Always call `storage_app_path()` and never hardcode `/flash/` or `/sdcard/.epd/`; total Internal Flash Volume LittleFS capacity is `4.375 MiB`, so larger apps should target the TF Card Volume (`--volume sd`).
- **Atomic update sequence**: The device installer extracts `.sap` into `.app-install`, verifies SHA-256 digests, and checks `target` plus Stage B symbols first, **requesting the running version to exit and atomically swapping directories only after every check succeeds**; a corrupt or incompatible package never disrupts the running version.
- **Archive debug symbols**: Always archive `output/<id>.so.nostrip` alongside your released `.sap` so field crashes can be symbolicated using [Crash Forensics & Symbol Resolution](../troubleshooting/dynamic-app-debugging.md).

## Related Documentation

- [App Development Quick Start](../getting-started/quick-start.md)
- [App Lifecycle & Background Services](application-lifecycle.md)
- [Platform API Overview & Export Rules](../reference/api-reference.md)
- [Examples & Template Source Index](/en/guides/examples/)
