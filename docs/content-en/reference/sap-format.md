---
title: "SAP Package Format & Preflight"
description: "Binary framing of .sap archives, files.sha256 index rules, on-device Stage B Streaming Preflight for ELF32 symbols, and zero-toolchain offline verification."
---

# SAP Package Format & Preflight

`.sap` is the single-file distribution archive format for SiFli-EPD-Platform Dynamic Apps (currently version `1`). All integer fields are encoded in **little-endian byte order**, and file payloads are stored uncompressed to minimize CPU and memory overhead during on-device installation.

- Packager implementation: [tools/package_app.py](../../../tools/package_app.py)
- Offline validator: [tools/check_community_sap.py](../../../tools/check_community_sap.py)
- On-device parser & preflight: [src/ui/platform/app_sap.c](../../../src/ui/platform/app_sap.c), [src/ui/platform/app_package.c](../../../src/ui/platform/app_package.c), [src/ui/platform/app_installer.c](../../../src/ui/platform/app_installer.c)

## 1. Binary Archive Format

### Archive Header (32 Bytes, `<8sIIQQ`)

| Offset | Size | Field | Value & Constraints |
| --- | --- | --- | --- |
| `0` | 8 | `magic` | `SIFLSAP\0` (7 ASCII bytes followed by 1 `0x00` byte) |
| `8` | 4 | `version` | `1` |
| `12` | 4 | `file_count` | Total number of file records (`2`–`8192`, including `app.json` and `files.sha256`) |
| `16` | 8 | `total_bytes` | Total byte length of the entire `.sap` file; must match the exact archive file size (capped at 1 GiB) |
| `24` | 8 | `reserved` | `0` |

### File Record (48-Byte Header `<HHQ32sI` + Path + Payload)

Each record packs its fixed header, UTF-8 path bytes, and raw file payload back-to-back with no alignment padding:

| Offset | Size | Field | Value & Constraints |
| --- | --- | --- | --- |
| `0` | 2 | `path_bytes` | UTF-8 byte length of the path (excluding any trailing `\0`, max 159 bytes) |
| `2` | 2 | `flags` | `0` |
| `4` | 8 | `file_bytes` | Payload size in bytes |
| `12` | 32 | `sha256` | Raw 32-byte SHA-256 digest of the payload |
| `44` | 4 | `reserved` | `0` |

### Canonical Record Ordering & `files.sha256`

1. **Record 0 is fixed as `app.json`**: Contains the complete package manifest generated during packaging (see [App Manifest (app.json)](app-manifest.md#package-generated-fields)).
2. **Record 1 is fixed as `files.sha256`**: Covers every payload file (excluding `app.json` and `files.sha256` itself), formatted one entry per line as `<64-char lowercase hex>  <relative path>\n` (two ASCII spaces + LF newline), with unique paths sorted in strictly ascending UTF-8 byte order; `files_sha256` in `app.json` is the SHA-256 of this file.
3. **Record 2 and onward**: Map 1:1 to the entries in `files.sha256` in strictly ascending UTF-8 path byte order (typically `<id>.so`, optional `icon.ezip`, optional `codecs/<lib>.so`, and `res/...`).

### Path & Capacity Constraints

- Maximum total archive size **1 GiB**, maximum record count **8192**, maximum `app.json` size **64 KiB**, and maximum `files.sha256` size `8192 × (160 + 67)` bytes (`EPD_PACKAGE_PATH_MAX = 160`).
- Paths must be `/`-separated relative paths of at most 159 UTF-8 bytes and 8 directory levels; empty segments, `.`, `..`, control characters, `\`, and `:<>"|?*` are forbidden, segment names may not end with a space or dot, and symbolic links as well as Windows reparse points are rejected.
- **Note**: Format ceilings do not reflect free space on device; the Internal Flash Volume (`4.375 MiB` LittleFS) must simultaneously hold the staging directory `.app-install` alongside existing files during installation, so large apps should be installed to the TF Card Volume (`/sdcard`).

## 2. Two-Stage On-Device Preflight & Atomic Commit

To prevent corrupted or incompatible packages from disrupting a running previous version of an app, the on-device installer follows a **"validate first, stop old version second, commit atomically"** pipeline:

```text
Upload / Select .sap
  ├─ Stage A (Metadata Preflight): Validate archive header, app.json structure, abi=2, package_format=1, target match, and volume conflict
  │     (Note: volume_conflict is returned as a structured error by portal_package.c in the Portal layer before queuing the install job)
  ├─ Staging Unpack: Stream into .app-install while computing 32 KiB-buffered SHA-256 digests; verify files.sha256 and full manifest fields (including sleep_cover / widgets)
  ├─ Stage B (Streaming ELF32 Preflight, while the old app continues running):
  │     • Verify <id>.so and every codecs/<lib>.so are ARM32 little-endian shared ELF objects
  │     • Scan all undefined relocations in SHT_REL with st_shndx==0 and binding != STB_LOCAL (including STB_WEAK),
  │       blocking the 32 private memory primitives and checking every import against kernel __rtmsymtab
  │     • Scan main module SHT_DYNSYM to verify required entry points app_main and epd_app_info (plus epd_app_background when background:true)
  ├─ Stop Old Version: Request shutdown of the old app's UI page and Managed Background Service ONLY after Stage A & Stage B pass (35 s timeout)
  └─ Transactional Commit: stage_data() prepares data migration → persist app-transaction.bin on updates or cross-volume moves only → rename old dir to .app-old →
                           atomically publish .app-install as apps/<id> (code_committed=true) → publish_data() → clean up backups and cache
```

Any failure at any stage returns a structured `reason_code` (such as `wrong_target`, or `missing_import` accompanied by the exact `missing_symbol`); for full troubleshooting details, see [Troubleshooting & Installer Error Codes](../troubleshooting/troubleshooting.md#2-installer-error-code-dictionary-reason_code).

## 3. Zero-Toolchain Offline Verification (Local & Community CI)

`tools/check_community_sap.py` implements ARM ELF32 section-header and relocation parsing in pure Python, matching the exact semantics of on-device RT-Thread `dlelf.c` and Stage B Streaming Preflight so community CI pipelines can validate `.sap` packages **without installing ARM GCC or SiFli-SDK**:

```powershell
# Validate archive framing, SHA-256 digests, manifest constraints, blocked private symbols, and entry symbols only
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap"

# Inside an extracted epd-app-sdk directory, also verify all imported symbols and target board compatibility
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports firmware/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu
```

Validation exits with code `0` on success and prints a JSON report (including `archive_sha256`, `installed_bytes`, and per-module `load_bytes` and `import_count`); on failure it exits with code `1` and reports the exact `error` reason.

## Related Documentation

- [App Manifest (app.json)](app-manifest.md)
- [Device Portal HTTP API](portal-api.md)
- [App Runtime & Installation Transactions](../architecture/application-runtime.md)
- [Troubleshooting & Installer Error Codes](../troubleshooting/troubleshooting.md)
