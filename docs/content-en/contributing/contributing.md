---
title: "Contributing Guide"
description: "Development workflows, pre-submission verification checklists, security hygiene rules, and bug report templates for Dynamic App and platform firmware contributors."
---

# Contributing Guide

Welcome to the SiFli-EPD-Platform open-source community! Whether you are building third-party Dynamic Apps or improving core firmware, heterogeneous compute components, and developer documentation, follow the workflow below for your area.

## 1. Dynamic App Contributor Workflow

We recommend developing third-party and community Dynamic Apps against the standalone Portable App SDK (`epd-app-sdk`) and running zero-toolchain offline verification before submitting:

1. Scaffold your project with `python tools/epd_dev.py init <id> --template <hello|cfgdemo|managed|ai> --dir <dir>`.
2. Follow core platform contracts:
   - Use a 1–7 character `[a-z0-9_]` app ID and avoid reserved identifiers (`all`, `none`, `Main`, `settings`, `files`, `portal`);
   - Allocate large buffers via `epd_app_alloc(..., EPD_APP_PSRAM)` and release them symmetrically on `GUI_APP_MSG_ONSTOP` or worker exit;
   - Keep background service `priority` within `20`–`RT_THREAD_PRIORITY_MAX - 1` and `stack_size` within `2048`–`32768`, responding cleanly to `EPD_SERVICE_STOP` and balancing sleep locks;
   - Maintain localized UI copy in `i18n/strings.json` and call `epd_get_str()` strictly on the UI thread.
3. Run both local build checks and standalone `.sap` verification before submitting:

```powershell
python tools/epd_dev.py build --dir "C:/work/myapp"
python tools/check_community_sap.py "C:/work/myapp/output/myapp.sap" `
  --exports "C:/work/epd-app-sdk/firmware/exports.json" `
  --target sf32lb57-epd-gyd7n6_hcpu
```

## 2. Platform Firmware & Documentation Contributor Workflow

### Repository Directory Layout

- `src/ui/`, `src/platform/`, `src/services/`, `src/boards/`: Resident platform UI shell, public C APIs, system services, and board-level drivers;
- `components/`: Cross-core HCPU/ACPU compute components and storage/wireless subsystems;
- `modules/`: Official Dynamic Apps plus shared source components under `modules/common/`;
- `tools/`: Build orchestration, release packaging, export-table generation, and developer CLI utilities;
- `docs/`: VitePress developer documentation site sources and automated quality checks.

### Pre-Submission Checklist

| Scope of Change | Required Verification |
| --- | --- |
| Platform firmware & services | Verify clean builds for at least both default `release` and `RELEASE_SLIM=1`; guard any new debug MSH command with `#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)`. |
| New or modified public C APIs | Update public header declarations, `RTM_EXPORT`, `tools/app_profile.py`, `tools/build_app_sdk.py`, `docs/scripts/gen-api-index.mjs`, and caller app import checks in lockstep. |
| Core runtime logic & regressions | Run `python tests/run.py quick` (or `full` when touching reader, display refresh, or storage); document on-device test coverage whenever hardware behavior changes. |
| Developer documentation | Run `npm test && npm run build` inside `docs/` to verify all links, JSON code blocks, fenced container closures, symbol indexes, and search indexes. |

### Code & Repository Hygiene

- Never commit plaintext Wi-Fi passwords, AI/speech API keys, Device Web Portal credentials, private test accounts, or developer-machine absolute paths.
- Never leave ad-hoc serial debug printfs in submitted patches; emit structured status fields and stable error codes instead.
- In every pull request description, clearly state: **the problem solved, the design approach, exact verification commands run and their outcomes, and any hardware testing limitations**.

## 3. Issue Reporting Template

Include the following details when filing a bug report to speed up root-cause analysis:

1. **Hardware & Firmware Identity**: The single-line `epd_boot:` serial banner (including `target`, `variant`, `abi`, and `build_id`).
2. **Sanitized Diagnostic Bundle**: Output from `python tools/epd_dev.py diag --host <device-ip> --user <user> --output diag.json` (recursively strips structured sensitive credentials; review raw serial logs before sharing publicly).
3. **Reproduction Steps & Expected vs. Actual Behavior**: For `.sap` installation failures, include `reason_code`, `missing_symbol`, and `check_community_sap.py` output; for crashes or hangs, include the symbolicated backtrace reconstructed via [Crash Forensics & Symbolication](../troubleshooting/dynamic-app-debugging.md).

## Related Documentation

- [Extending Platform APIs & Exports](platform-development.md)
- [SiFli-SDK Pinning & Board Bring-Up](sdk-board.md)
- [Firmware & App Build Guide](../build/building.md)
- [Development Best Practices](../development/best-practices.md)
