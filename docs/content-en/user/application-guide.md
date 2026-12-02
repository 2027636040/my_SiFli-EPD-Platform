---
title: "Built-in & Official Apps Guide"
description: "Operating guide for official Dynamic Apps including Bookshelf, Weather, AI Chat, Content Board, Calendar, Gallery, Music, Notes, and Vocabulary."
---

# Built-in & Official Apps Guide

This guide walks through the features and everyday operations of each official Dynamic App. For system settings, connectivity, and general device controls, see the [Device User Guide](user-guide.md). Which app icons appear on your home screen depends on the packages currently installed and loaded on the device.

## Bookshelf (`books`)

| Feature | Steps | Result |
| --- | --- | --- |
| Open a book | Copy TXT, EPUB, Markdown, or supported MOBI files onto accessible storage, then tap a title in Bookshelf or Files. | Resumes from your last reading position; books with valid metadata display their title and cover art. |
| Page turns & fast refresh | Swipe left on the page body for the next page or swipe right for the previous page (or use hardware buttons / tap zones). | Rapid consecutive page turns automatically switch to low-latency `DU_FAST` mode, followed by an automatic 16-grayscale clarity restoration refresh once you pause. |
| Reading menu | Swipe up on the page body. | Opens table of contents, reading progress, typography controls, and display settings. |
| Typography & system font | Open **Typography** to adjust font size, weight, line spacing, and page margins, or enter font management to switch the global system font. | Font size, weight, line spacing, and margins preview live while the menu remains open; switching the global system font saves your preference and installs it into the Flash font slot on the next reboot for the entire OS and all apps. |
| Home widget & sleep cover | Add the **Continue Reading** widget (`4x1`/`4x2`, with cover thumbnail) to the home screen; select Bookshelf under **Settings → Home & Lock Screen → Wallpaper → Sleep Cover Source**. | Jump straight to your active reading progress from the home screen, and automatically display the current book cover or typeset poster during Wallpaper System Sleep. |
| Landscape reading | Choose **Display → Screen Orientation** in the reading menu; tap again to return to portrait. | Reflows pagination around your current reading position and docks the menu bar along the left edge; exiting back to Bookshelf restores portrait orientation. |
| Footnote popovers | Tap a footnote reference marker inside the body text. | Opens a scrollable footnote popover anchored near the marker; tap outside to dismiss. |
| AI Reading Companion | Open **AI Reading Companion** from the reading menu, pick an authorized AI service, and ask a question or run a quick summary preset. | Streams a contextual answer grounded in the text of the current page. |

## Content Board (`board`)

Opening Content Board renders title headers, sticky notes, checklist cards, and live digests published by platform apps (such as the Weather digest or AI Summary demo); if a digest source app is not installed, the template's defined empty state is shown while static cards remain unaffected. A top-right action button lets you publish the current board as a sleep cover poster in one tap (takes effect when Content Board is selected under **Settings → Home & Lock Screen → Wallpaper → Sleep Cover Source**).

Custom board layouts can be managed directly from the **App Settings** page (long-press the Content Board icon on the home screen or navigate to **Settings → Apps & Storage → App Settings** and select Content Board):
- **Import from TF Card**: Pick a `.json` template file through the system file picker; before saving, the app validates JSON syntax, complexity bounds (max `64 KiB` per file, up to `32` cards, max nesting depth `16`, `128 B` title limit, `2048 B` body limit), and screen geometry boundaries, activating the layout atomically once verified.
- **Export Current Config**: Atomically exports the active board JSON to `/sdcard/board-export.json` on the TF card for editing and previewing on a computer.
- **Restore Default Template**: Clears any user override configuration and reverts to the default `layout.json` bundled inside the app package.

For template schema fields and desktop preview instructions using the shared renderer, see [Content Board Templates & Configuration](../development/board-templates.md).

## Weather (`weather`)

1. Copy [qweather.example.json](../../public/qweather.example.json), rename it to `qweather.json`, fill in your `api_key` and an `api_host` ending in `.qweatherapi.com`, and place it in the root directory of the TF card (`/sdcard/qweather.json`).
2. Open Weather settings under **Settings → Apps & Storage → App Settings** and choose **Import Config from TF Card**.
3. Enter or search for a city ID and confirm (supports quick switching from recent city history).
4. Open Weather and tap Refresh to view current conditions, multi-day forecasts, and air quality; when offline, the app retains the last fetched dataset and update timestamp, and automatically syncs updates to the Content Board digest and the **Live Weather** home widget (`2x1`/`4x1`).

## AI Chat (`ai_demo`)

First configure an AI provider and model under **Settings → AI & Speech Services → AI Services** (or under **Platform AI** in the Device Web Portal) and grant authorization to `ai_demo`. Open the app, choose a model, and submit prompts via the on-screen keyboard or voice input to view streaming responses (tap Stop at any time to abort generation). Supports web search (when supported by the selected model and provider configuration, with QR codes rendered for cited sources), TTS read-aloud with an auto-read toggle, and a dedicated conversation history screen (supporting session renaming and deletion).

## Calendar (`calendr`)

Supports Gregorian year/month/week/day views across 1901–2099 alongside Chinese lunar calendar annotations, plus events, birthdays, anniversaries, countdown days, daily/weekly/monthly/yearly recurrence rules, persistent system notification reminders, event search, a date calculator, `.calbak` backups, and `.ics` import/export. You can add the **Today's Schedule** widget (`2x1`/`2x2`/`4x2`) to the home screen and publish the day's lunar date and agenda as a Calendar sleep cover poster from the app menu. Calendar data is stored on the Internal Flash Volume, and scheduled reminders continue firing on time via system services even after exiting the app. See [modules/calendr/README.md](../../../modules/calendr/README.md) for source-level details.

## Gallery (`gallery`)

Gallery declares `"file_volume": "sdcard"` and `"sleep_cover": true` to browse and decode PNG, JPG, and JPEG images stored on the TF Card Volume, supporting directory-level page turns, returning to the exact folder position, and publishing the currently viewed image as a sleep cover; image reading stops cleanly whenever the TF card is removed or handed over to USB TF Card Reader mode.

## Music (`music`)

Supports browsing and playing MP3, WAV, and FLAC audio with sequential, repeat-list, repeat-one, and shuffle modes, playback queue management, favorites, M3U8 playlist import and saving, a sleep timer, and Bluetooth audio output. After leaving the app or locking the screen, you can control playback from Control Center or the **Music Player** home widget (`4x1`/`4x2`, with direct track skip and play/pause buttons), and publish a Now Playing poster as the sleep cover; **when Music is installed on the Internal Flash Volume and playing a Flash-stored track, turning on TF Card USB Reader mode keeps playback running without interruption**. Voice recording or online speech sessions that require the microphone pause Music automatically under the platform media lease policy and resume playback once finished.

## Notes (`notes`)

All notebooks reside under the `Notes/` directory on the TF Card Volume (while the app binary itself may be installed on Internal Flash). Supports notebook categories, automatic body saving, bold/italic/heading/blockquote formatting, paragraph reordering and undo/redo, PNG/JPEG image attachments, to-do items and a cross-note to-do summary view, multi-select move, search and sorting, trash restore/empty, up to 1 hour of 16 kHz mono WAV background voice recording with timestamped markers and synchronized playback, speech-to-text transcription, AI note organization (previewed and confirmed before writing changes), and import/export of plain TXT, Markdown-with-attachments ZIP, and full backup ZIP archives (exported to `Notes/Exports`). See [modules/notes/README.md](../../../modules/notes/README.md) for details.

## Vocabulary (`words`)

Select your wordbook scope and daily new-word target in Vocabulary settings, then advance spaced-repetition reviews using four recall ratings (Forgot / Hard / Good / Easy); the dictionary lookup view provides phonetic transcriptions, definitions, example sentences, word inflections, and personal wordbook management. Supports adding the **Word of the Day** widget (`2x1`/`4x1`) to the home screen and publishing a Word of the Day sleep cover poster. Vocabulary databases are bundled inside the `.sap` package; ensure the system clock is set accurately before starting date-scheduled review sessions.

## Developer Example Apps

`hello` (touch and Cold-State Checkpoint demo), `cfgdemo` (async configuration demo), `netdemo` (network state demo), `memdemo` (canonical managed-memory app demo), and `aisum` (AI summary and TTS read-aloud demo) showcase platform APIs for developers; see the [Examples & Template Source Index](/en/guides/examples/) and [Your First Dynamic App](../development/first-application.md).
