---
title: "Power State Machine & Resume"
---

# Power State Machine & Resume

Because E-Ink retains its displayed image at zero power, the device spends the vast majority of reading pauses idle. The platform power subsystem (`src/ui/platform/epd_power.c`, `src/boards/board_pm.c`, `src/platform/epd_compute_pm.c`) is architected around **tiered low-power policies**, **explicit power constraints (Sleep Locks)**, and **deterministic sleep/shutdown barriers**, balancing ultra-low standby draw with predictable interactive wakeups.

## Power Tiers & State Partitioning

The platform strictly distinguishes five operating depths so touch-guard Screen Lock is never conflated with whole-system deep sleep:

| State | CPU / PM Sleep Policy | Interaction & Peripheral State | Entry Conditions & Wakeup Sources |
| --- | --- | --- | --- |
| **Active** | Runtime normal idle policy `normal_policy` (≥ 2 ms): `PM_SLEEP_MODE_LIGHT` on production builds, `PM_SLEEP_MODE_IDLE` under `TEST_DEBUG=1`; holds `IDLE` constraint during HV/VCOM Keep-Alive | Touch, physical keys, networking, display, and background tasks operate normally | Touch/key input, page rendering, or active audio/USB/network workloads |
| **Foreground Standby (`EPD_FOREGROUND_STANDBY`)** | Switches to `sleep_policy = PM_SLEEP_MODE_DEEP` (entry threshold ≥ 30 ms, bounded Tickless wait cap 500 ms) | Screen remains unlocked displaying the active page; entered **only when the touch controller is explicitly powered off (`bsp_touch_disabled() == true`)**, Wi-Fi is off (`PA08 == PIN_LOW`), BT PAN is off, frontlight is at 0%, display is idle, no popup/Control Center/navigation transition/install or storage handoff is active, zero Sleep Locks are held, and idle time ≥ 400 ms; invokes `epd_panel_sleep()` to place TPS65185 into cold sleep (~10 µA) and automatically parks the TF card SDMMC2 clock when idle | Because touch interrupt pin `PA02` is not an AON wakeup source, **touch cannot wake Foreground Standby**; wakes via physical keys (`KEY1` / `PA34`) or the ≤ 500 ms bounded timer (which also periodically polls TF card insertion/removal and USB VBUS attachment) |
| **Screen Lock (Locked)** | Uses `normal_policy` or proceeds into system sleep depending on active constraints | Triggers a clean full refresh (`epd_refresh_request_full()`) upon entry; blocks ordinary touch navigation, throttles non-interactive background refreshes to 60 s (`EPD_REFRESH_LOCK_INTERVAL_MS`), suspends the frontlight, and displays the lock overlay or dynamic lockscreen content | Lock timeout or short press of the power button; unlocked via the power button or dragging the bottom 42 Hz horizontal slider to ≥ 85% (handing off with hot rails via `epd_refresh_abort_animation()`) |
| **Wallpaper System Sleep (`POWER_ASLEEP`)** | `sleep_policy = PM_SLEEP_MODE_DEEP` (≥ 30 ms, **identical across all build variants including `TEST_DEBUG=1`**) | Suspends wireless radios and background peripherals, renders the sleep cover/wallpaper with a clean full refresh, and parks storage and panel PMIC in deep sleep | Entered once the sleep timeout expires and all Sleep Locks are released; woken by physical keys followed by ordered subsystem resume |
| **Shutdown** | Power-off (PMU Hibernate) | Flushes app state, full-refreshes the shutdown wallpaper, suspends peripherals, places MPI2 NOR Flash into deep power-down, and cuts main power | Holding the power button for 3 seconds (power menu), system power-off request, or debug command `sys_poweroff` (note: battery over-discharge is handled by hardware protection / UVLO cutoff; automatic low-battery software shutdown is not currently enabled in firmware) |

::: info Build Variants vs. Sleep Policies
- `LIGHT` (default `release` / `DEBUG_CONSOLE=1` / `RELEASE_SLIM=1`) vs. `IDLE` (`TEST_DEBUG=1`) differs **solely in the runtime normal idle policy (`normal_policy`)**: `TEST_DEBUG=1` uses `IDLE` so UART RX stays continuously online to receive automated serial test commands, and must therefore not be used for standby power acceptance testing.
- Upon entering **Wallpaper System Sleep (`POWER_ASLEEP`)**, every build variant uniformly registers `sleep_policy = PM_SLEEP_MODE_DEEP`. See [Daily Debugging & Build Variants](../troubleshooting/development-debugging.md) for details.
:::

## Power Constraints & Sleep Lock Arbitration

Subsystems and Dynamic Apps declare "do not enter system sleep right now" to the power state machine through reference-counted power constraints:

- **Hardware & System Constraints**: Active USB Card Reader session, ongoing audio playback or microphone recording, E-Ink HV/VCOM Keep-Alive (holding `PM_SLEEP_MODE_IDLE`), open `ACPU` compute sessions (guarded by `epd_compute_pm.c`), and in-flight app installation transactions.
- **Dynamic App Sleep Locks**: While executing non-interruptible background network downloads, synchronization, or speech transcription jobs, Dynamic Apps acquire and release constraints in matched pairs via `epd_service_sleep_acquire()` / `epd_service_sleep_release()`. When a managed service stops, the runtime automatically reclaims any residual Sleep Locks it left behind so a single buggy app can never prevent the device from sleeping.

## Sleep, Resume & Shutdown Barriers

### Entering Wallpaper System Sleep

Once all system sleep preconditions are satisfied, the `epd_power.c` state machine advances across deterministic phase barriers (while `epd_compute_pm.c`, registered as an RT-Thread PM device `suspend` hook, vetoes `DEEP` sleep with `-RT_EBUSY` whenever `ACPU` transport is not yet parked):

```text
1. POWER_PREPARING:
   Call sleep_guard_prepare(), suspend frontlight, enter refresh maintenance mode, pause Device Web Portal,
   kick off ordered peripheral suspend (network_time → battery → btpan → wlan), then once the display is idle,
   build the sleep cover/wallpaper and request a clean full refresh (epd_refresh_request_clean_full() sets HV keep-alive to 0 ms automatically)
2. POWER_DRAWING → POWER_DRAINING:
   Wait until physical full refresh of the wallpaper finishes, all peripherals report suspended,
   frontlight output reaches zero, no physical keys are pressed, and the Sleep Lock count reaches zero
3. Park Storage & Panel into POWER_ASLEEP:
   Call storage_set_sleep(true) and sleep_guard_commit(),
   then call board_pm_set_system_sleep(true) (suspending touch, calling epd_panel_sleep() to switch TPS65185 into COLD_SLEEP,
   and registering sleep_policy = PM_SLEEP_MODE_DEEP), and finally invoke ui_run_active(false)
```

If a wakeup key press or high-priority interrupt arrives during preparation, the state machine safely aborts sleep entry and rolls back cleanly to the Active state without state tearing. Inside the `LIGHT` and `DEEP` sleep transition hook (`BSP_PowerDownCustom`), whenever the TF card is idle with `DAT0` high, the platform also parks the SDMMC2 clock (`SD_CLKCR_STOP_CLK`) automatically.

### Wake Resume Sequence (`resume_locked()`)

Upon wakeup, the runtime reconstructs the execution environment in strict dependency order:

1. Call `ui_run_active(true)` (`pm_scenario_start(PM_SCENARIO_UI)`) first to boost system clocks;
2. Call `board_pm_set_system_sleep(false)` to restore `normal_policy` alongside board-level peripheral and touch controller power;
3. Call `storage_set_sleep(false)` and `sleep_guard_cancel()` to resume storage volumes and clear the sleep guard;
4. Call `epd_compute_resume_dispatch()` to wake the `ACPU` coprocessor and compute scheduler, followed by reader font services and wireless/battery peripherals;
5. Destroy the sleep wallpaper view, invoke `portal_resume()` and `app_service_resume()`, and restore the frontlight and foreground page refresh scheduler.

### Shutdown Orchestration, `SHUTDOWN_RETRY` & Hardware Power-Off

Full device shutdown is coordinated between outer `board_service.c` (`POWER_REQUESTED` → `POWER_SAVE` → `POWER_STOP` → `POWER_FINALIZE`) and inner `epd_power.c` (`SHUTDOWN_WAIT` → `SHUTDOWN_DRAW` → `SHUTDOWN_DRAIN` → `SHUTDOWN_PERIPHERALS` → `SHUTDOWN_READY`):

- **Outer State Flush & Unload**: Sequentially triggers app `flush()` callbacks, stops services, and unloads dynamic modules, culminating in `POWER_FINALIZE`, which shuts off the frontlight, TF card, and touch power rails, waits for MPI DMA idle, halts `LCPU`, places MPI2 NOR Flash into deep power-down (`HAL_FLASH_DEEP_PWRDOWN`), and calls `HAL_PMU_EnterHibernate()`.
- **2000 ms Hard Timeout Fallback for Shutdown Wallpaper**: If shutdown wallpaper submission fails to complete within `SHUTDOWN_WALLPAPER_TIMEOUT_MS` (2000 ms), the state machine advances directly to `SHUTDOWN_DRAIN` so a display fault can never wedge the device on the shutdown screen.
- **Peripheral Suspend `SHUTDOWN_RETRY`**: If suspending peripherals fails during `SHUTDOWN_PERIPHERALS`, the state machine enters `SHUTDOWN_RETRY` and retries at 200 ms intervals until peripherals park cleanly or timeout handling finishes before cutting hardware power.

## Related Documentation

- [Power Management & Sleep Locks](../services/power-management.md)
- [Display Fast Path, Input & Scheduling](display-input.md)
- [Daily Debugging & Build Variants](../troubleshooting/development-debugging.md)
