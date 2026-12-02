---
title: "Display Fast Path, Input & Scheduling"
---

# Display Fast Path, Input & Scheduling

Because Electrophoretic Display (E-Ink) panels exhibit physical imaging latencies in the hundreds of milliseconds to full seconds—orders of magnitude slower than conventional LCDs—relying blindly on generic GUI full-frame composition and unconditional waveform submission introduces noticeable sluggishness and wasted power during page turns and typing. Around the E0470A03 panel and LVGL 9, the platform implements an end-to-end **E-Ink Refresh Fast Path, waveform scheduler, and input coordination architecture**.

## Six Refresh Modes & Custom Waveforms

The refresh coordinator (`src/ui/platform/epd_refresh.c`) and panel policy layer (`epd_policy.c`) expose **6** active `EpdDrawMode` modes (plus zero-valued `INVALID`), selected explicitly by applications per scenario or arbitrated automatically by the system:

| Mode Enum | Underlying Waveform & Physical Characteristics | Target Scenarios |
| --- | --- | --- |
| `EPD_DRAW_MODE_AUTO` | Automatically switches between partial refresh (GL16) and cumulative full refresh (GC16) | General-purpose page interactions and menu navigation |
| `EPD_DRAW_MODE_FULL` | Full-screen 16-grayscale clear and redraw (`WAVE_MODE_FULL` / GC16), eliminating ghosting completely | Switching books, full-image previews, reaching cumulative partial-refresh thresholds, Screen Lock / shutdown wallpaper, depolarization protection |
| `EPD_DRAW_MODE_PARTIAL` | Fast 16-grayscale partial refresh (`WAVE_MODE_PARTIAL` / GL16) | Standard body-text page turns, list navigation, and localized status bar updates |
| `EPD_DRAW_MODE_INPUT` | Vendor monochrome DU waveform (mode `1`) | Keyboard typing echo, text input focus updates, and low-temperature (`< 10 °C`) fallback |
| `EPD_DRAW_MODE_FAST` | Built-in zero-DC bipolar short-pulse `EPD_WAVE_DU_FAST` (mode `17`) | **Rapid consecutive L8 reading page-turn bursts** (automatically falls back to vendor DU mode `1` below `< 10 °C`) |
| `EPD_DRAW_MODE_A2` | Built-in zero-DC ultra-fast `EPD_WAVE_A2_ULTRA` (mode `18`) | **Slider dragging and 30–42 Hz interactive animations** (paired with the 85.4 Hz Ring-LUT Animation pipeline) |

Built-in fast waveforms compensate drive duration dynamically in real time using the SoC TSEN die temperature sensor (`< 10 °C` falls back to vendor DU; `< 18 °C` scales pulse width ×1.35; `≥ 36 °C` scales pulse width ×0.85). Beyond the board-level waveform partition (`wave_table`), the platform allows Dynamic Apps to load custom per-screen partial waveforms (`epd_app_lut_load()`, magic `EL57`, 1..64 phases, drive codes `0/1/2`, requiring unchanged transitions and the final phase to remain `0`).

## End-to-End E-Ink Refresh Fast Path

The display framebuffer runs natively in **`LV_COLOR_FORMAT_L8` (`CONFIG_LV_COLOR_DEPTH_8=y`)**: standard UI screens stream directly as L8 strips via **EPIC Render-List band rendering** (`DRV_EPIC_NEW_API` / `epd_rl_band_cb`), eliminating intermediate RGB565 framebuffers and 256-entry ARGB8888 palette conversions. For high-frequency reading page turns and interactive animations, `epd_refresh.c` and the E0470A03 panel driver chain five coordinated optimizations:

```text
HCPU-local render produces L8 reader frame (15–25 ms)
        │
        ├──[Standard UI / floating popup occlusion]──► LVGL native L8 + EPIC Render-List band streaming
        │
        └──[Unoccluded & area ≥ 200,000 px]──────────► ① L8 Direct Bypass (try_prepare_l8_bypass)
                                                          Skips LVGL/EPIC rendering; writes directly into mixed[] when idle or stages async frame
                                                                  │
                                                                  ▼
                                                       ② Rapid Burst Detection & Waveform Selection
                                                          • Consecutive page turns within 1150 ms → enter built-in zero-DC DU_FAST (EPD_DRAW_MODE_FAST)
                                                          • Idle for 1150 ms → trigger automatic 16-grayscale Crisp Settle refresh
                                                                  │
                                                                  ▼
                                                       ③ Lossless Leading & Trailing HOLD Phase Trimming (epd_active_phase_range)
                                                          Scans active (old<<4|new) grayscale transitions in mixed[],
                                                          trimming unexcited leading and redundant trailing HOLD phases (strictly keeping 1 trailing 0 V discharge phase)
                                                                  │
                                                                  ▼
                                                       ④ Two-Tier HV/VCOM Keep-Alive & TPS65185 Hot Standby
                                                          • fast_burst (DU_FAST/A2/INPUT): VCOM keep-alive 150 ms + HV rail keep-alive 1250 ms
                                                          • Standard partial refresh: HV rail keep-alive 250 ms
                                                          • Crisp Settle / Full refresh / Screen Lock: immediate release (0 ms) → TPS65185 STANDBY_HOT (~150 µA)
                                                          • Foreground Standby / Wallpaper System Sleep: epd_panel_sleep() → COLD_SLEEP (~10 µA)
```

### 1. Native L8 Rendering & L8 Direct Bypass

Inside the `LV_EVENT_RENDER_START` hook, `try_prepare_l8_bypass()` inspects whether the dirty refresh region is covered by a single unoccluded, opaque L8 reader image spanning **200,000 pixels or more** (`≥200k px`). When satisfied, the pipeline bypasses LVGL/EPIC strip rendering altogether, merging pixels directly into the driver's `mixed[]` state buffer via `epd_display_direct_l8_*` when idle (or staging asynchronously via `epd_display_prepare_l8_*` when overlapping an in-flight scan). Whenever floating menus, annotation popovers, or status bar dropdowns overlap the reading canvas, the pipeline falls back seamlessly to native L8 + EPIC Render-List band rendering so arbitrary UI overlays composite with pixel-accurate fidelity.

### 2. Rapid Page-Turn Burst `DU_FAST` & Automatic 16-Grayscale Crisp Settle

When a user taps or presses page-turn keys rapidly in succession, any follow-up L8 page turn arriving within an **1150 ms** window marks the frame `CHANGE_FAST` and switches to `EPD_DRAW_MODE_FAST` (built-in zero-DC short-pulse `EPD_WAVE_DU_FAST`, automatically falling back to vendor DU below `< 10 °C`) for minimal page-turn latency while resetting the **1150 ms** settle timer. As soon as the user pauses on the target page to read, timer expiration automatically dispatches a crisp 16-grayscale settle refresh, restoring smooth anti-aliased glyph edges and full illustration tonal gradation.

### 3. 85.4 Hz Ring-LUT Animation / 42 Hz Zero-DC Pipeline & Depolarization Protection

For high-rate interactive gestures—slider dragging, Control Center pull-down, and Screen Lock slide-to-unlock—the panel driver (`epd_e0470a03.c`) implements a pixel-level **85.4 Hz subframe-clocked Ring-LUT Animation streaming pipeline** (~12 ms per subframe, `PIPE_EPOCHS = 120`):

- **Unified App & Slider Integration**: Applications bracket transient interactive animations with `epd_app_animation_begin(screen)` / `epd_app_animation_end(screen)`, while native `lv_slider` dragging hooks into the same pipeline automatically. The framework boosts the LVGL refresh tick from 100 ms to 22 ms, driving smooth 30–42 Hz localized updates with strictly zero-DC bipolar parameters (`epd_display_pipe_begin(12, 14, 2)`, i.e., `12B / 2B+14W`; falling back to `A2_ULTRA` if unavailable), and finishes automatically with a flashless `GL16_FAST` crisp polish and 16-grayscale settle.
- **Non-Blocking Hot-Rail Fast Abort (`epd_refresh_abort_animation` / `epd_display_pipe_abort`)**: When an animation must transition immediately to a new screen (for instance, completing an 85% horizontal slide-to-unlock gesture on the lock screen), calling the fast-abort API halts the pipeline right after the current ~12 ms subframe, skips redundant polish phases, and keeps the HV/VCOM rails hot so the destination screen begins rendering with zero startup delay.
- **836-Tile L1 Hash Dirty Detection**: Tile-level hashes skip PSRAM writes across unchanged regions, substantially reducing memory bus bandwidth.
- **Fast-Erase Polish & Depolarization Budget**: The driver tracks `fast_erased_mask` (`apply_fast_polish`) and automatically schedules a GC16 full-refresh depolarization pass once cumulative fast binary refreshes reach **30 frames** (`EPD_DEPOL_THRESHOLD_DEFAULT = 30`), preserving long-term optical uniformity across the E-Ink film.

### 4. Two-Tier HV/VCOM Keep-Alive & TPS65185 Hot/Cold Standby

Cold-starting the E-Ink high-voltage rails (VGH/VGL/VCOM) incurs tens of milliseconds of ramp and stabilization latency on every refresh. The refresh coordinator and panel driver cooperate via two-tier dynamic HV/VCOM Keep-Alive (`epd_display_set_rail_keepalive_ms()` and `epd_display_set_vcom_keepalive_ms()`):

- **Rapid Bursts (`DU_FAST` / `A2` / `INPUT`)**: Holds VCOM active for **150 ms** (enabling zero-wait hot-VCOM continuation) and holds the HV rails for **1250 ms** (spanning consecutive page turns and the crisp-settle window);
- **Standard Partial Refresh**: Holds the HV rails for **250 ms** (covering double-taps and immediate fine adjustments);
- **Crisp Settle, Full Refresh, or Entering Screen Lock / Sleep**: Sets keep-alive to **0 ms** (bleeding HV rails immediately upon scan completion).

While HV rails remain kept alive, the display subsystem holds a `PM_SLEEP_MODE_IDLE` constraint. Once HV rails discharge, the TPS65185 PMIC parks in **`STANDBY_HOT` (~150 µA)** by default, keeping `WAKEUP` asserted high so PMIC registers stay intact without I²C re-initialization. Upon entering Foreground Standby or Wallpaper System Sleep, `epd_panel_sleep()` pulls `WAKEUP` low to enter **`COLD_SLEEP` (~10 µA)**, executing a full cold-start power-up sequence on the next wake.

### 5. Lossless Leading & Trailing HOLD Phase Trimming

Before kicking off physical scanout, `epd_active_phase_range()` inspects every `(old << 4 | new)` grayscale transition pair actually present in `mixed[]`, **trimming both unexcited leading HOLD phases and redundant trailing HOLD (zero-voltage) phases** while strictly preserving **1 mandatory trailing 0 V capacitor-discharge HOLD phase** (`end = last + 2`). This optimization is strictly **lossless**—every pixel receives the exact same physical drive voltage waveform, eliminating only dead wait frames.

## Three Rendering Stages & Concurrency Boundaries

Every screen update is partitioned into three observable stages so applications and power management synchronize deterministically rather than guessing with fixed delays:

1. **Pixel Computation Complete**: The application or HCPU-local `epd/reader-render` completes `RR_FINISH` and flushes D-Cache.
2. **Frame Submission Complete**: The UI thread commits changes to LVGL, triggering draw traversal and `mixed[]` composition.
3. **Physical Refresh Complete**: All panel waveform phases finish driving and emit a refresh-complete notification; system sleep, shutdown wallpapers, and landscape rotation transitions all synchronize on physical refresh completion as their hard barrier.

## Display Rotation & Input Coordination

### Dynamic Landscape Support

The physical panel resolution is 684 × 1216. Applications can request `LV_DISPLAY_ROTATION_270` landscape orientation (changing the logical viewport to 1216 × 684) via `epd_app_reader_landscape(lv_obj_t *screen, bool enabled)`. Display scan orientation and touch coordinate remapping switch atomically together, and the framework restores the default portrait orientation automatically when the app exits its landscape page.

### Touch, Physical Keys & Threading Model

- **Single UI Thread Rule**: Every LVGL object creation, style mutation, event callback, and refresh request must execute on the main UI thread; background worker threads must marshal results back through a managed service's `ui_process` callback (paired with `epd_service_ui_request()`).
- **Input Device Coordination**: FT5446 capacitive touch events and physical keys (page-turn buttons and power button) route through a unified input dispatcher. Entering the built-in Screen Lock triggers a clean full refresh and blocks ordinary touch navigation, leaving active only the bottom 42 Hz horizontal slide-to-unlock bar (dragging right to ≥ 85% unlocks and hands off via hot-rail `epd_refresh_abort_animation()`, whereas releasing below threshold springs back over 160 ms) and physical key wakeups.
- **Global Input Method (IME)**: The system keyboard is hosted centrally by the UI shell; while raised, it automatically activates `INPUT` draw mode for responsive key-press echo while coordinating with the underlying page to suppress unintended full refreshes.

## Related Documentation

- [UI, Input & System Integration](../development/touch-ui.md)
- [UI Controls & Refresh API](../reference/api-ui-controls.md)
- [Reading Engine & Heterogeneous Compute](reading-architecture.md)
