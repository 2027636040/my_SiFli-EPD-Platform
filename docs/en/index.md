---
layout: page
pageClass: documentation-home
title: SiFli EPD Platform Developer Docs
description: Complete developer documentation for SiFli SF32LB57 E-Ink dynamic applications and platform firmware.
hero:
  name: SiFli EPD Platform Developer Docs
  titleLines:
    - SiFli EPD Platform
    - Developer Docs
  tagline: Build, verify, push, and debug E-Ink dynamic apps in minutes with the portable epd-app-sdk and epd_dev.py, or explore multi-core heterogeneous compute (HCPU/ACPU/LCPU), E-Ink refresh fast paths, and firmware build profiles.
  actions:
    - theme: brand
      text: 5-Minute App Quick Start
      link: /en/getting-started/quick-start/
    - theme: alt
      text: Firmware Build & Flash
      link: /en/getting-started/getting-started/
    - theme: alt
      text: API Reference
      link: /en/reference/api-reference/
    - theme: alt
      text: Installer Error Codes
      link: /en/troubleshooting/troubleshooting/
journeys:
  - badge: Dynamic App Developers
    title: Build .sap Apps Without Compiling Firmware
    description: Download the paired epd-app-sdk, initialize a starter template with epd_dev.py, verify symbol imports, pack a .sap bundle, and hot-install via Web Portal.
    cta: Start Building Apps
    link: /en/getting-started/quick-start/
  - badge: Platform & Board Engineers
    title: Build Firmware, Trim Profiles & Extend APIs
    description: Master SCons build variants (release / DEBUG_CONSOLE / TEST_DEBUG / RELEASE_SLIM), partition maps, RTM export extensions, and release bundling.
    cta: Explore Firmware Build
    link: /en/platform/build/building/
  - badge: AI Coding Agents & Tooling
    title: Zero-Drift Schemas & Symbol Indexes
    description: Directly consume llms.txt, llms-full.txt, api-index.json, and app.schema.json so IDE agents generate compliant dynamic apps on the first pass.
    cta: Browse Exported Symbols
    link: /en/reference/api-index/
  - badge: End Users & QA
    title: Device Operation, Web Portal & Official Apps
    description: Learn hardware buttons and gestures, Web Portal book/app management, Content Board layout import/export, and TF-card firmware updates.
    cta: Read User Manual
    link: /en/getting-started/user/user-guide/
sections:
  - title: Get Started
    link: /en/getting-started/
    description: Dual-track onboarding for dynamic app developers and firmware engineers, core platform concepts, and device management.
    links:
      - text: App Development Quick Start (epd-app-sdk)
        link: /en/getting-started/quick-start/
      - text: Firmware Build & Initial Flash
        link: /en/getting-started/getting-started/
      - text: Core Platform Concepts
        link: /en/getting-started/core-concepts/
      - text: Device Connectivity & Web Portal
        link: /en/getting-started/device-management/
  - title: App Guides
    link: /en/guides/
    description: Task-oriented engineering guides covering lifecycle, UI scaling, memory admission, localization, platform services, and starter templates.
    links:
      - text: App Lifecycle & Background Services
        link: /en/guides/development/application-lifecycle/
      - text: App Memory & Resource Admission
        link: /en/guides/development/application-memory/
      - text: AI & Speech Service Integration
        link: /en/guides/services/ai-services/
      - text: Examples & Templates Source Index
        link: /en/guides/examples/
  - title: Reference
    link: /en/reference/
    description: Source-synchronized C APIs, app.json manifest specification, .sap binary container format, and Device Portal HTTP API.
    links:
      - text: Platform API Overview & Export Rules
        link: /en/reference/api-reference/
      - text: Auto-Generated Exported Symbol Index
        link: /en/reference/api-index/
      - text: App Manifest (app.json) & Schema
        link: /en/reference/app-manifest/
      - text: Device Portal HTTP API
        link: /en/reference/portal-api/
  - title: Architecture
    link: /en/architecture/
    description: Multi-core division of labor (HCPU/ACPU/LCPU), HCPU-local rasterization and L8 direct-bypass refresh, accounted memory, and compute protocols.
    links:
      - text: System Architecture Overview
        link: /en/architecture/architecture/
      - text: Display Fast Path, Input & Scheduling
        link: /en/architecture/display-input/
      - text: Memory Governance & Storage System
        link: /en/architecture/memory-storage/
      - text: Compute Component Protocols
        link: /en/architecture/components/document/
  - title: Troubleshooting
    link: /en/troubleshooting/
    description: Build variant debug matrix, epd_boot startup banner, structured diagnostic bundles, installer error codes, and crash symbolication.
    links:
      - text: Daily Debugging & Build Variants
        link: /en/troubleshooting/development-debugging/
      - text: Troubleshooting & Installer Error Codes
        link: /en/troubleshooting/troubleshooting/
      - text: Crash Forensics & Symbolication
        link: /en/troubleshooting/dynamic-app-debugging/
      - text: Frequently Asked Questions (FAQ)
        link: /en/troubleshooting/faq/
  - title: Platform & Build
    link: /en/platform/
    description: Full SCons build configuration, one-click release bundling & offline community .sap verification, API export rules, and contribution guide.
    links:
      - text: Firmware & App Build Guide
        link: /en/platform/build/building/
      - text: Build Configuration & Partition Table
        link: /en/platform/build/build-configuration/
      - text: Release Bundling & SDK Pairing
        link: /en/platform/build/release/
      - text: Extending Platform APIs & Exports
        link: /en/platform/contributing/platform-development/
---

<DocumentationHome />
