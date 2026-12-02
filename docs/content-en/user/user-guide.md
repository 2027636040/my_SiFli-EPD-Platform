---
title: "Device User Guide"
description: "Hands-on operating guide for end users and QA testers: hardware buttons and gestures, wireless connectivity, display and frontlight, font typography, app management, firmware updates, and factory reset."
---

# Device User Guide

This guide covers daily operations and system settings on the device. For detailed instructions on Bookshelf, Content Board, Calendar, Notes, Music, Weather, AI Chat, Gallery, and Vocabulary, see the [Built-in & Official Apps Guide](application-guide.md). An app icon appears on the home screen only after its package is installed and loaded successfully.

## Power, Screen Lock & Navigation

| Action | Steps | Result |
| --- | --- | --- |
| Power on | Press the physical power button (`KEY1`) to boot the device and wait for the home screen to appear. | Loads saved system settings and internal apps; factory-fresh defaults start with the frontlight turned off. |
| Screen Lock | Short-press the power button while the device is awake. | Enters the Screen Lock screen while preserving the active app state. |
| Unlock | Drag the bottom **Slide to Unlock** slider to the right end (about 85% progress; if a custom Dynamic Lock Screen app is active, follow that app's unlock prompt). | Returns to the previous app or the home screen. |
| Wake from sleep | After the device enters Wallpaper System Sleep (sleep cover or wallpaper), short-press the power button and slide to unlock. | Resumes normal operation and automatically reconnects wireless links according to saved settings. |
| Power off / Restart | Hold the power button (`KEY1`) for ~3 seconds to open the power menu, then select **Power Off** or **Restart**. | On power off, persists state, performs a full refresh to render the power-off wallpaper, turns off the frontlight, and cuts power; on restart, flushes storage cleanly and reboots. |
| Back, Home & Recent Apps | Full-screen gestures: swipe inward from the side edge to go back, swipe up from the bottom edge to return home, or swipe up from the bottom and hold to open **Recent Apps** (with **Clear All**); Navigation Bar mode provides dedicated Back, Home, Recent Apps, **Voice Input**, and Hide Bar buttons. | Navigates between pages or manages foreground apps; active music playback or audio recording continues per app policy. |
| Touch Lock recovery | After turning off touch input in Control Center, **hold physical button `KEY2` for ~1.5 seconds**. | Immediately re-enables the touchscreen and displays an unlock confirmation so touch input cannot be accidentally locked out. |

## Home Layout, Folders & Widgets

- **Free grid & bottom Dock**: The home screen uses a 4×5 free grid (up to 6 pages, swipe left/right to turn pages) paired with a persistent bottom Dock holding up to 4 pinned apps; you can switch between **Single-Layer Classic Home** and **App Drawer Mode** in Home settings.
- **Dual-size folders**: Drag an app icon onto another app or folder to group them; supports both `1×1` compact folders and `2×2` direct-launch large folders (up to 8 direct-launch slots, with the 9th slot showing a thumbnail overflow entry), plus folder renaming, member management, and ungrouping.
- **Home widgets**: Supports the built-in clock widget as well as app-declared widgets (`2×1`, `2×2`, `4×1`, `4×2`), letting you glance at digests or control music playback directly from the home screen without keeping the app open; long-press a widget to move, resize, or remove it.
- **Edit mode & layout backup**: Long-press an empty area on the home screen to enter edit mode (tap `+ Widget`, switch home mode, or restore the default layout); swipe down from any empty area on the home screen to open the Notification Center (left half) or Control Center (right half). Custom layouts are persisted to `/flash/system/home_layout.bin` and can be exported and restored through the Device Web Portal.

## Wireless Connectivity & Web Portal

1. Go to **Settings → Wireless & Connectivity → WLAN** to enable Wi-Fi and join a router; to pair Bluetooth headphones or use phone tethering, open **Bluetooth** in the same category.
2. The platform automatically prefers an available WLAN connection and falls back to a connected Bluetooth Personal Area Network (PAN); pairing standard Bluetooth headphones alone does not provide internet access.
3. To transfer files, install apps, back up your home layout, or configure AI and speech services from a browser, open **Wireless Transfer** to view the LAN URL or start the device hotspot (`http://192.168.169.1/`); see [Device Connectivity & Web Portal](../getting-started/device-management.md) for step-by-step instructions.

## USB File Transfer

1. Insert a TF card and connect the device to your computer with a USB data cable.
2. Go to **Settings → Wireless & Connectivity → USB** and enable **TF Card Reader**; once your computer mounts the removable drive, copy books, images, music, fonts, or `.sap` packages.
3. While USB transfer is active, the device suspends local TF card access; when finished, safely eject the removable drive on your computer first, then turn off the **TF Card Reader** toggle on the device.
4. Once the device remounts the TF card, follow the on-screen prompt to confirm loading apps stored on the card (if the screen is locked, this prompt is deferred until you unlock the device).

## Display, Frontlight, Sound & Power

At the top of the main Settings screen sits the **Device Info Card** (displaying device name, system summary, battery level, and free internal space; tap it to open **About Device**), followed by 8 settings categories:

| Setting | Path & Controls | Effect |
| --- | --- | --- |
| Frontlight | Open **Settings → Display & Frontlight → Frontlight** and use the power toggle, fine-grained `−`/`+` step buttons (1% steps at ≤10%, 5% steps above 10%), brightness slider, 3 color temperature modes (Cool / Mixed / Warm), or **3 scene presets** (Dark Room Night Reading: 10% Warm / Everyday Indoor: 45% Mixed / Bright Light Boost: 85% Cool). | Brightness and color temperature update immediately; turning off the frontlight in bright ambient light significantly reduces power consumption. |
| UI Scale | Switch among 5 global scale levels (90%–120%) under **Settings → Display & Frontlight → UI Scale**. | Scales text and touch hit targets proportionally across the system UI and scale-aware Dynamic Apps. |
| System Navigation | Switch between full-screen gestures and the bottom navigation bar under **Settings → Display & Frontlight → System Navigation**. | Full-screen gestures are enabled by default on first boot. |
| Full Refresh Interval | Adjust the automatic full-refresh interval under **Settings → Display & Frontlight → Full Refresh Interval**, or tap **Full Refresh** in Control Center. | Performs a complete waveform refresh to clear ghosting thoroughly. |
| Sound & Alerts | Adjust master volume, independent Media / Notification / Touch channel volumes, global mute, and alert tones under **Settings → Sound & Alerts**. | Software mixing overlays touch clicks and notification chimes seamlessly while music plays over the speaker. |
| Screen Lock, Wallpaper & Sleep Cover | Configure lock screen style, wallpaper, Screen Lock timeout, and Wallpaper System Sleep timeout under **Settings → Home & Lock Screen**; under **Wallpaper**, switch **Sleep Cover Source** (System Wallpaper or sleep-cover-capable Dynamic Apps such as Bookshelf / Gallery / Music / Calendar / Content Board / Vocabulary). System Wallpaper supports the default wallpaper, a single image, or **Select Rotation Folder** (cycles through PNG/JPG/JPEG files alphabetically on each sleep transition). | Locks the screen after Foreground Standby inactivity, then renders the sleep cover or wallpaper and enters low-power Wallpaper System Sleep when no background Sleep Lock is held. |

Active audio playback, voice recording, USB card-reader sharing, or ongoing Device Web Portal transfers hold a Sleep Lock that defers system sleep. Swipe down from the top bezel or an empty area on the left side of the home screen to open the **Notification Center** (supports per-item dismissal via `×`, **Clear All**, and left/right paging), or swipe down on the right side to open the **Control Center**—featuring 6 quick tiles (**Wi-Fi**, **Bluetooth**, **Frontlight Warmth**, **Full Refresh**, **Wireless Transfer**, and **Touch Lock**; long-press Wi-Fi, Bluetooth, or Frontlight Warmth to jump straight to its settings page), frontlight and master volume sliders, a media playback card, Screen Lock and Settings shortcuts, and a preview of the 2 most recent notifications.

## System Font & Typography

- **System Font (system-wide)**: To import an external TrueType (`.ttf`) font on the device, copy the font file onto the TF card first, then navigate to **Settings → Display & Frontlight → System Font → Install Font** and pick the file. The device previews sample glyphs and estimates usage against the **`5.875 MiB`** Flash system font slot; once you confirm and reboot, DFU flashes the font into the system font slot so it **applies globally across the system UI and all apps** (and no longer depends on the TF card after installation).
- **Book typography controls**: Open **Typography** from the Bookshelf reading menu to preview font size, weight, line spacing, and page margins in real time; selecting a different global system font saves it as preferred and applies it on the next reboot.

## App & File Management

| Action | Steps | Result |
| --- | --- | --- |
| Install app | Open **Settings → Apps & Storage → Install App**, or tap a `.sap` file directly in **Files** and choose **Install App Directly** from the bottom action sheet. | Places the app icon on the home screen once verification succeeds. |
| Update app | Select a `.sap` package with the same app ID and a higher version number from the same entry point. | Upgrades the app in place on its existing installation volume while preserving app data. |
| Uninstall app | Open **Settings → Apps & Storage → Uninstall App** (or long-press the app icon on the home screen) and confirm uninstallation. | Removes the app binaries and rebuildable cache while retaining user business data per platform policy. |
| Load TF card apps | Confirm the prompt upon inserting a TF card, or trigger loading manually under **Settings → Apps & Storage**. | Displays valid Dynamic Apps installed on the TF card on the home screen. |
| File Manager & quick actions | Open **Files** to view dual-volume Internal Flash / TF Card capacity cards, breadcrumb navigation, and 5 category filter tabs (All / Books / Images / Audio / Apps); tap a file to open it with its associated app, or **long-press any file or folder** to bring up the bottom action sheet (install `.sap` directly, set image as lock wallpaper, open, details, rename, and two-step confirmed delete). | Streamlines local file organization and content launching. |
| View storage & memory | Open Storage Management or Memory Usage under **Settings → Apps & Storage** or **Settings → General & Time**. | Displays Flash/TF file storage breakdown and live runtime RAM/PSRAM usage respectively. |

## Time, Language & AI / Speech Service Configuration

- **AI & Speech Services**: Open **Settings → AI & Speech Services** directly from top-level Settings (also reachable via **General & Time** or the Device Web Portal) to centrally configure platform-managed AI and online speech accounts and per-app authorizations; the Weather app manages its own credentials separately under **Settings → Apps & Storage → App Settings**.
- **General & Time**: Open **Settings → General & Time** to configure **Date & Time** (automatic network time sync, manual clock setting, time zone, and 12/24-hour format), **Language** (instant live switching between Chinese and English UI), and **Reset** options.

## Firmware Update, Reset & About Device

### Firmware Update (TF Card DFU)

Open **Settings → Firmware Update** from top-level Settings:
- **Select TF Card Update Package**: Copy a DFU update ZIP generated by the platform packaging tools onto the TF card, tap **Select TF Card Update Package**, pick the archive, and confirm—the device reboots automatically to apply the partition update.
- **Enter Firmware Recovery Mode**: Reboots manually into the bare-metal DFU package selector (`KEY2`/`KEY3` move the cursor, `KEY1` confirms; before erasing begins, you can select `Exit and reboot` to return safely to the OS).

### Reset Options

Reset options are located under **Settings → General & Time → Reset**. On the TF Card Volume, `/sdcard/.epd/` stores platform-managed apps, business data, and caches, whereas books, images, music, and the `Notes` directory outside `.epd` are treated as regular user files (see [Glossary & Abbreviations](../reference/glossary.md)):

| Option | Scope of Impact |
| --- | --- |
| Reset WLAN & Bluetooth | Clears saved Wi-Fi networks and Bluetooth pairing records. |
| Format TF Card | Erases the entire TF card (including `.epd` and all regular user files); the Internal Flash Volume is unaffected. |
| Factory Reset | Wipes user settings, installed apps, and internal data on the Internal Flash Volume; if you confirm cleaning the TF card as well, deletes only that card's `.epd` directory while preserving regular user files such as `Notes`, books, images, and music. |

If Factory Reset prompts that it is waiting for the original TF card, reinsert that card and choose Retry, or select **Keep TF Card & Finish Reset** to skip card cleanup (completed internal Flash reset steps are not rolled back).

### About Device

- Tap the **Device Info Card** at the top of the main Settings page to open **About Device**, where you can edit the device name and view the device model, firmware version, and build date; open **Status Info** underneath to inspect the current IP address, Wi-Fi MAC address, Bluetooth address, and system uptime.
