---
title: "Content Board Templates & Config"
description: "Author Content Board JSON templates that comply with complexity and geometric hard limits, import and export configs from on-device settings, integrate platform service summaries, and preview source-identical SVGs on PC."
---

# Content Board Templates & Config

The Content Board (`board`) uses declarative JSON to describe a page title and a grid of cards, supporting both static text cards and live platform service summary cards (such as weather `weather`, the AI summary example `aisum`, and others). Template parsing and geometric layout are executed by the exact same C source (`modules/board/board_model.c`), enabling both on-device rendering and source-identical SVG preview generation on PC.

## 1. On-Device Configuration Management & Sleep Cover (`board` v6)

Content Board (`board`) v6 declares `"settings": true` and `"sleep_cover": true`. Users and developers can publish the current board as a sleep cover poster with a single tap in the top-right corner of the board (`epd_app_publish_cover_poster("board", ...)`), or manage templates directly from the on-device settings page:

1. Long-press the **Content Board** icon on the launcher (or navigate to **Settings → Apps & Storage → App Settings → Content Board**).
2. Execute any of three atomic operations (implemented by `board_store_import()` / `board_store_export()` / `board_store_reset_default()`):
   - **Import from TF Card**: Select a `.json` file via the system file picker; before overwriting, the app automatically performs full validation of JSON syntax, complexity ceilings, and screen-boundary geometry, applying the configuration atomically once validation succeeds;
   - **Export Current Config**: Atomically export the active configuration to `/sdcard/board-export.json` on the TF Card Volume (`/sdcard`);
   - **Restore Default Config**: Clear the user override configuration and fall back to the built-in `res/layout.json` bundled in the app package.

### Configuration File Storage Paths

| Install Volume | Bundled Default Config | User Override Config (Read First) |
| --- | --- | --- |
| Internal Flash Volume (`4.375 MiB` LittleFS) | `/flash/apps/board/res/layout.json` | `/flash/data/board/layout.json` |
| TF Card Volume (`/sdcard`) | `/sdcard/.epd/apps/board/res/layout.json` | `/sdcard/.epd/data/board/layout.json` |

## 2. JSON Template Structure & Field Reference

```json
{
  "version": 1,
  "title": "My Board",
  "layout": {
    "columns": 2,
    "margin": 24,
    "gap": 16,
    "padding": 20
  },
  "cards": [
    {
      "title": "Today's Focus",
      "text": "Read twenty pages.\nOrganize one new note.",
      "height": 240,
      "span": 2
    },
    {
      "title": "Weather Summary",
      "summary": "weather",
      "empty": "Weather not yet fetched",
      "height": 280
    },
    {
      "title": "AI Summary",
      "summary": "aisum",
      "empty": "Open AI Summary app to generate",
      "height": 280
    }
  ]
}
```

| Field | Required | Type & Meaning |
| --- | --- | --- |
| `version` | Yes | Integer, currently fixed at `1`. |
| `title` | Yes | Page title string. |
| `layout` | No | Layout parameter object; defaults to `columns: 1, margin: 24, gap: 16, padding: 20` when omitted. |
| `layout.columns` | No | Positive integer column count. |
| `layout.margin` / `gap` / `padding` | No | Non-negative integer pixel values (outer margin, row/column gap, and card inner padding). |
| `cards` | Yes | Array of card objects (may be empty). |
| `cards[].title` | Yes | Card title string. |
| `cards[].text` | One of two | Static body text (supports `\n` line breaks); mutually exclusive with `summary`, and exactly one of the two must be provided. |
| `cards[].summary` | One of two | Platform summary source identifier (the `board_model.c` parser accepts `^[a-z0-9_]{1,32}$`; when subscribing to a Dynamic App, supply its 1–7 character app ID per the manifest specification); reads the published summary only without auto-launching or installing the corresponding app. |
| `cards[].empty` | No | Placeholder text shown when the summary source is not installed or its content is empty (up to 128 UTF-8 bytes); when omitted, the device automatically displays a localized empty-state string following the active system language, while the PC SVG preview renders `"暂无摘要"` by default. |
| `cards[].height` | Yes | Total card height in pixels; must not be less than `2 × padding + 72`. |
| `cards[].span` | No | Number of columns spanned; defaults to `1` and must satisfy `1 <= span <= columns`. |

### Publishing Summaries from Custom Dynamic Apps

Any Dynamic App (`.sap`, ABI v2) with a Managed Background Service only needs to call `epd_service_publish_summary(service, text)` when its work finishes (see [AI Summary & TTS Example](../../examples/ai_summary/README.md)). Configuring `"summary": "<app_id>"` in the Content Board (`board`) automatically subscribes to and displays the latest summary (the platform summary buffer holds up to 95 bytes of valid body text).

## 3. Unified Complexity & Geometric Hard Limits

To prevent malformed or oversized templates from exhausting memory, both on-device loading and PC preview enforce the following hard limits prior to memory allocation (source: [modules/board/board_model.h](../../../modules/board/board_model.h#L10-L14)):

| Constraint | Macro Constant | Hard Ceiling |
| --- | --- | --- |
| Single template JSON file size | `BOARD_JSON_MAX_BYTES` | **65,536 bytes (64 KiB)** |
| Maximum card count | `BOARD_MAX_CARDS` | **32 cards** |
| Maximum JSON nesting depth | `BOARD_MAX_DEPTH` | **16 levels** |
| Maximum title length (UTF-8) | `BOARD_TITLE_MAX_BYTES` | **128 bytes** |
| Maximum per-card body length (UTF-8) | `BOARD_TEXT_MAX_BYTES` | **2,048 bytes** |

In addition, the parser immediately rejects **duplicate keys, unknown fields, negative values / integer overflow**, and any card that exceeds the screen's geometric bounds (a fixed `64 px` header region at the top of the page is reserved for the title, back button, and set-cover button, requiring `2 × margin < w`, `2 × margin + 64 <= h`, per-card width `cw > 2 × padding`, and per-card vertical space for a `44 px` title plus at least `28 px` of body area).

## 4. Built-in Reference Templates & Source-Identical PC SVG Preview

The repository ships with two built-in reference layouts:
- [modules/board/res/layout.json](../../../modules/board/res/layout.json): Two-column daily dashboard (full-span focus card, quick memo, optional weather summary, and reading notes).
- [modules/board/res/templates/reading.json](../../../modules/board/res/templates/reading.json): Single-column reading plan (reading goals, optional weather summary, and scratchpad).

In any terminal with a C compiler installed (Visual Studio Native Tools / GCC / Clang), you can run the source-identical preview script directly to verify card geometry and catch out-of-bounds errors before importing onto a device:

```powershell
python tools/preview_board.py --data path/to/layout.json --output board-preview.svg --summary "weather=Sunny 22°C, light breeze"
```

The script compiles the real `board_model.c` implementation to compute card rectangles using a default `684 × 1216` viewport (overridable via `--width` / `--height`). Open the generated SVG in any modern browser to inspect the layout (note: browser font rasterization and line wrapping may differ slightly from on-device MiSans rendering, while all geometric bounds match identically).

## Related Documentation

- [Built-in & Official Application Guide](../user/application-guide.md#content-board-board)
- [AI Summary & TTS Example](../../examples/ai_summary/README.md)
- [Platform API Overview & Export Rules](../reference/api-reference.md)
