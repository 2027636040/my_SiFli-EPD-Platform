---
title: "App Manifest (app.json)"
description: "Source-declared fields, package-generated fields (including target and build_id), JSON Schema constraints, and installer validation rules for Dynamic App app.json manifests."
---

# App Manifest (app.json)

The `app.json` file at the root of every Dynamic App project declares the application's identity, versioning, localized display names, and system capabilities. When packaging into a `.sap` archive, the build tooling validates all source fields and injects integrity digests and target-board metadata.

The source-manifest fields specified on this page are published alongside a machine-readable JSON Schema at `/schema/app.schema.json` (identical to `epd-app-sdk/docs/app.schema.json` in the Portable App SDK and `tools/app.schema.json` in the platform repository; fields injected automatically by the packager are documented under [Package-Generated Fields](#package-generated-fields) below).

## Complete Source Example

```json
{
  "abi": 2,
  "id": "myapp",
  "version": 1,
  "data_version": 1,
  "name": "Demo App",
  "default_locale": "en_us",
  "localized_names": {
    "en_us": "Demo App",
    "zh_cn": "演示应用"
  },
  "background": false,
  "settings": false,
  "lockscreen": false,
  "sleep_cover": false,
  "widgets": [
    {
      "id": "summary",
      "title": "Summary",
      "template": "metric",
      "sizes": ["2x1", "4x1"]
    }
  ],
  "file_extensions": ["txt", "md"],
  "file_volume": "sdcard"
}
```

## Source-Declared Fields

### Required Fields

| Field | Type | Constraints & Description |
| --- | --- | --- |
| `abi` | Integer | **Fixed at `2`** (matching `EPD_APP_ABI`). Any other value is rejected at both build time and on-device installation (`incompatible_abi`). |
| `id` | String | Matches `^[a-z0-9_]{1,7}$` (1–7 lowercase ASCII letters, digits, or underscores). Must match `EPD_APP_DEFINE("<id>")` and the main module filename `<id>.so`; standalone Portable App SDK (`epd-app-sdk`) project folder names do not need to match `id`, whereas in-tree `modules/<id>/` directories must match `id`. |
| `version` | Integer | Positive integer `1`–`4294967295`. During an in-place update, the new package's `version` **must be strictly greater than** the currently installed version, otherwise installation is rejected (`already_installed`). |
| `data_version` | Integer | Positive integer `1`–`4294967295`, identifying the persistent data format version. See the update rules below. |
| `name` | String | Default display name, validated by the runtime as 1–47 UTF-8 bytes (while JSON Schema `maxLength: 47` counts Unicode code points, multi-byte CJK names must stay within 47 UTF-8 bytes). |

::: danger Reserved App IDs
The following IDs and built-in firmware page IDs are reserved and cannot be used by Dynamic Apps: `all`, `none`, `Main`, `settings`, `files`, `portal`. Enforcement by layer: `tools/app.schema.json`, `tools/epd_dev.py` (`init` and static checks), and offline validator `tools/check_community_sap.py` reject all 6 reserved IDs; on-device `app_sap.c` rejects `Main` due to uppercase letters, while `app_catalog.c` rejects built-in page collisions `Main`/`settings`/`files`/`portal` (`all`/`none` are intercepted by host tooling and Schema).
:::

### Optional Capability Fields

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `default_locale` | String | — | Matches `^[a-z]{2,3}_[a-z]{2}$` (e.g., `"zh_cn"`, `"en_us"`). Required whenever `i18n/*.json` exists; must appear together with `localized_names` and cover the full locale set of the translation files. |
| `localized_names` | Object | — | Per-locale display name map; every value must be a 1–47 byte UTF-8 string, and the key set must match the `i18n/*.json` locale set exactly and include `default_locale`. |
| `kind` | String | `"module"` | Spec-reserved values `"module"` (standard dynamic module) and `"resources"` (resource-only package: omitted `settings`/`background` fields serialize as explicit `false` in the final package, and setting `settings: true`, `background: true`, `lockscreen: true`, `file_volume`, or non-empty `file_extensions` is rejected; requires an icon). Currently `tools/package_app.py` requires `--module` and has not yet enabled `"resources"` packaging. |
| `background` | Boolean | `false` | When `true`, the module must export `epd_app_background` for its Managed Background Service (visible in both `exports.map` and ELF `SHT_DYNSYM`), otherwise Stage B Streaming Preflight fails with `missing_import`. |
| `settings` | Boolean | `false` | When `true`, registers an app settings entry under **Settings -> Apps & Storage -> App Settings** and in the home-screen long-press menu, launching `app_main()` with `page=settings`. |
| `lockscreen` | Boolean | `false` | When `true`, lets the user select this app as an interactive Screen Lock under **Settings -> Home & Lock Screen -> Lock Screen Style**; launched with `lockscreen=1` when Screen Lock activates. |
| `sleep_cover` | Boolean | `false` | When `true`, lists the app under **Settings -> Home & Lock Screen -> Wallpaper -> Sleep Cover Source**, allowing it to pre-publish sleep covers via `epd_app_publish_cover_file()` / `epd_app_publish_cover_l8()` / `epd_app_publish_cover_poster()` (displayed during Wallpaper System Sleep without loading `.so`). |
| `widgets` | Array of Objects | `[]` | Declares home-screen widgets provided by the app (at most **2** active per app, `EPD_APP_MAX_WIDGETS = 2` — excess entries are truncated on device, though every array item undergoes structural validation). Each entry supports `id` (required, 1–23 bytes, `[A-Za-z0-9_-]`), `title` (optional, max 31 bytes, falling back to the app display name when omitted), `template` (optional: `"metric"` default / `"progress"` / `"list"` / `"media"` / `"actions"` / `"canvas"`), and `sizes` (optional string array chosen from `"2x1"` / `"2x2"` / `"4x1"` / `"4x2"`, defaulting to `["2x1"]` when omitted or containing no valid entries). Snapshots or L8 canvases are published at runtime via `platform/epd_widget.h`, and home-screen rendering never loads `.so`. |
| `file_extensions` | Array of Strings | `[]` | Declares supported file extensions (lowercase ASCII letters or digits only, no leading dot, no duplicates), e.g., `["png", "jpg", "jpeg"]`. |
| `file_volume` | String | Any volume | Optional `"flash"` or `"sdcard"`, restricting file type associations strictly to the specified storage volume; **omit** this field when unrestricted (do not set `"any"`). |

### `data_version` Update Rules

- **Backward-compatible data layout**: When fixing bugs or adding backward-compatible fields only, increment `version` and **keep `data_version` unchanged** for a seamless in-place update.
- **Breaking data layout change**: Whenever an installed app has a non-zero `data_version`, the on-device installer **rejects in-place updates whose `data_version` differs** (returning `data_incompatible`) rather than guessing a migration path. If changing `data_version` is unavoidable, users must uninstall before reinstalling — or the app can keep `data_version` constant and migrate records internally using its own record-level version header.

### Minimal Valid Example for `background: true`

```c
const epd_background_t epd_app_background = {
    .run = my_service_run,
    .stack_size = 8192u,   /* Allowed range: 2048 ~ 32768 bytes */
    .priority = 24u,       /* Allowed range: 20 ~ RT_THREAD_PRIORITY_MAX - 1 */
    .network = true,
};
```

## Package-Generated Fields

The fields below are injected by `tools/package_app.py` into the `app.json` stored inside the final `.sap` archive — do not maintain them manually in your source `app.json`:

| Field | Generated Content & Validation Behavior |
| --- | --- |
| `package_format` | Package archive format version, currently fixed at `1`. |
| `target` | Target board identifier (from `board` in `app-profile.json`, e.g., `"sf32lb57-epd-gyd7n6_hcpu"`, max 47 bytes). Strictly matched against firmware `EPD_APP_TARGET` at install time; mismatches fail with `wrong_target`. |
| `build_id` | 64-character lowercase hex build fingerprint (SHA-256 computed by `tools/app_profile.py` over the complete profile JSON covering `platform_commit`, `sdk_commit`, compiler, compile/link flags, `rtconfig.h`/`cconfig.h`, all public platform `.h` headers, and compute component contracts for build provenance; the on-device installer enforces `abi`, `target`, and Stage B Streaming Preflight symbol resolution rather than requiring literal `build_id` equality). |
| `files_sha256` | Lowercase hex SHA-256 digest over all bytes of the packaged `files.sha256` manifest. |
| `load_bytes` | Address span from the first to the last loadable segment of `<id>.so` (includes inter-segment gaps and `.bss`; not equal to the `.so` file size and excludes dynamic runtime heap allocations). |
| `icon` | Automatically set to `"icon.ezip"` when an app icon is bundled. |
| `libraries` | Optional object mapping each private library `codecs/<name>.so` name (1–7 chars matching `[a-z0-9_]`, must not match the main app `id`) to its `load_bytes`. |

## Hard JSON Structural Limits & Offline Validation

The on-device parser ([app_sap.c](../../../src/ui/platform/app_sap.c)) enforces the following parsing safety bounds:
- Total manifest size must not exceed **64 KiB** (65,536 bytes);
- At most **64** top-level keys and a maximum JSON nesting depth of **16**;
- Duplicate keys, `\u0000` escapes, invalid UTF-8 byte sequences, and comment syntax are strictly rejected.

For local development or community CI, run these two commands to complete full pre-flash validation:

```powershell
# Static check of an app project (including app.json, i18n, and .so exported symbols)
python tools/epd_dev.py check --dir "C:/work/myapp"

# Zero-toolchain offline verification of the final .sap package (no ARM GCC required)
python tools/check_community_sap.py "C:/work/myapp/output/myapp.sap" --exports firmware/exports.json --target sf32lb57-epd-gyd7n6_hcpu
```

## Related Documentation

- [SAP Package Format & Preflight](sap-format.md)
- [Troubleshooting & Installer Error Codes](../troubleshooting/troubleshooting.md)
- [Multilingual Localization](../development/multilingual.md)
- [File Type Associations & Content Handoff](../development/content-handlers.md)
