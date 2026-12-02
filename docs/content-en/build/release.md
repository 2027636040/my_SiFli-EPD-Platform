---
title: "Release Bundling & SDK Pairing"
description: "Generate verified factory and data-preserving firmware release bundles alongside a paired epd-app-sdk with tools/build_release.py, and validate .sap packages offline via check_community_sap.py."
---

# Release Bundling & SDK Pairing

Every official platform release delivers both the **device firmware bundle** and its **paired Portable App SDK (`epd-app-sdk`)**, ensuring external Dynamic App developers build installable `.sap` packages against the exact same `target`, `build_id`, and `exports.json`.

## 1. Building Factory Firmware with the Eight Preinstalled Apps

From the platform repository root with the SiFli-SDK environment activated, build the release firmware (append `RELEASE_SLIM=1` when maximum Flash footprint reduction is needed):

```powershell
scons -C project --board=sf32lb57-epd-gyd7n6_hcpu --board_search_path=../boards `
  PREINSTALL=books,weather,ai_demo,board,calendr,gallery,music,notes `
  STORAGE_IMAGE=1 -j8
```

- The eight-app factory preinstall set covers Bookshelf, Weather, AI Chat, Content Board, Calendar, Gallery, Music, and Notes, and its combined footprint must fit within the `4.375 MiB` LittleFS Internal Flash Volume budget.
- If you also distribute optional standalone apps alongside the release (such as `words` or `hello`), include them via `APPS=` and archive both `app-packages/<id>.sap` and `modules/<id>/output/<id>.so.nostrip`.

## 2. Generating Release Deliverables in One Command (`tools/build_release.py`)

Once the firmware build finishes, run [tools/build_release.py](../../../tools/build_release.py) to verify every partition image against `ptab.json` size limits and bundle both paired ZIP archives automatically:

```powershell
python tools/build_release.py `
  --firmware project/build_sf32lb57-epd-gyd7n6_hcpu `
  --output outputs/release-v0.5.4
```

The output directory contains the following standard release deliverables:

| Deliverable | Contents & Purpose |
| --- | --- |
| `epd-firmware-<board>.zip` | Self-contained firmware distribution archive: partition binaries verified against required core images and all `ptab.json` ceilings (including `waveform/epd_waveform.bin` automatically collected per board and normalized to forward-slash `/` relative paths), `sftool_param.json` with `verify: true` enforced (full factory flash; `fs_root.bin` is bundled only when referenced by `sftool_param.json`), **`sftool_param_preserve_data.json`** with `fs_root.bin` stripped (data-preserving upgrade), `app-profile.json`, `epd_app_profile.h`, and `release-manifest.json` (carrying the `has_factory_fs_image` flag). |
| `epd-app-sdk-<board>.zip` | Paired Portable App SDK for external developers (generated via `tools/build_app_sdk.py`): contains `firmware/` (`exports.json`, `app-profile.json`, `rtconfig.h`, `cconfig.h`, `ptab.h`, `custom_mem_map.h`, `rtua.py`, `epd_app_profile.h`), mirrored public headers under `include/`, `tools/` (including `epd_dev.py` and `check_community_sap.py`), `templates/{hello,cfgdemo,managed,ai}`, `docs/{api-index.json,app.schema.json,AGENTS.md}`, and `sdk-manifest.json`. |
| `release-manifest.json` | Top-level release manifest recording `board`, `build_id`, `platform_commit`, `sdk_commit`, flash address/byte size/ceiling/SHA-256 for every image, and SHA-256 digests of both ZIP bundles. |

::: tip Generating the Portable App SDK Standalone
If you only need to regenerate the Portable App SDK without repackaging firmware images, run:
```powershell
python tools/build_app_sdk.py --firmware project/build_sf32lb57-epd-gyd7n6_hcpu --output-zip outputs/epd-app-sdk.zip
```
:::

## 3. Batch-Validating Distributable `.sap` Packages

Before publishing official apps or accepting community-submitted `.sap` packages, verify each archive with the zero-toolchain validator against the release's `exports.json`:

```powershell
# 1. Extract exports.json directly if you have not unpacked epd-app-sdk.zip
python tools/check_app_imports.py export `
  --firmware project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf `
  --profile project/build_sf32lb57-epd-gyd7n6_hcpu/app-profile.json `
  --output outputs/exports.json

# 2. Run full zero-toolchain verification on each candidate .sap package
python tools/check_community_sap.py project/build_sf32lb57-epd-gyd7n6_hcpu/app-packages/books.sap `
  --exports outputs/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu
```

To generate an integrity-checked distribution index (`app-catalogue.json`) across multiple official or third-party `.sap` packages, run `python tools/release_catalog.py`.

## 4. Offline Symbol Archiving & Release Acceptance Checklist

Debug symbols are intentionally excluded from end-user `epd-firmware-<board>.zip` bundles. Maintainers must archive the following artifacts per release version in internal release storage:
- Firmware `main.elf` and linker map files;
- `<id>.so.nostrip` for every shipped Dynamic App (plus `.so.nostrip` for any private shared libraries).

| Gate | Check Item | Acceptance Criteria |
| --- | --- | --- |
| Source & Provenance | Verify `platform_commit` and `sdk_commit` in `release-manifest.json` | Working tree is clean and both commits are traceable in Git. |
| Regression Suites | Run `python tests/run.py full` (plus Ubuntu CI `linux-asan`) and `python tests/hardware/desktop_smoke.py --port COM9` | Host regression suites and V1.1 single-USB-C hardware baseline checks pass completely. |
| Self-Contained Bundles | Extract `epd-firmware-<board>.zip` and `epd-app-sdk-<board>.zip` into a clean directory outside the repo | `sftool` JSON configs contain zero build-host absolute paths; `epd_dev.py init` + `build` succeeds standalone. |
| Privacy & Hygiene | Audit preinstalled `fs_root.bin` contents and sample configs | Zero personal accounts, plaintext Wi-Fi passwords, AI/speech API keys, or temporary test files. |
| Variant Spot-Check | Inspect the serial `epd_boot:` banner on the flashed release variant (`release` or `RELEASE_SLIM=1`) | `target`, `variant`, `abi=2`, and `build_id` match `release-manifest.json` verbatim. |

## Related Documentation

- [Firmware & App Build Guide](building.md)
- [Build Configuration & Partition Table](build-configuration.md)
