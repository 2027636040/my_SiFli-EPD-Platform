---
layout: page
pageClass: documentation-home
title: SiFli EPD Platform 开发者文档
description: 面向 SiFli SF32LB57 墨水屏动态应用与固件开发者的完整文档体系。
hero:
  name: SiFli EPD Platform 开发者文档
  tagline: 使用便携式 epd-app-sdk 与 epd_dev.py 快速构建、推送与调试墨水屏动态应用，或深入了解多核异构计算（HCPU/ACPU/LCPU）、墨水屏刷新快路径与固件裁剪体系。
  actions:
    - theme: brand
      text: 应用开发 5 分钟上手
      link: /getting-started/quick-start/
    - theme: alt
      text: 固件编译与烧录
      link: /getting-started/getting-started/
    - theme: alt
      text: 接口参考
      link: /reference/api-reference/
    - theme: alt
      text: 安装错误码速查
      link: /troubleshooting/troubleshooting/
journeys:
  - badge: 动态应用开发者
    title: 无需编固件，独立构建 .sap
    description: 下载与固件配套的 epd-app-sdk，通过 epd_dev.py 一条命令初始化模板、校验符号、打包并通过 Portal 推送到真机。
    cta: 开始应用开发
    link: /getting-started/quick-start/
  - badge: 平台与板级开发者
    title: 编译固件、裁剪变体与扩展能力
    description: 掌握 SCons 构建变体（release / DEBUG_CONSOLE / TEST_DEBUG / RELEASE_SLIM）、分区表、RTM 导出扩展与发布打包。
    cta: 查看固件构建
    link: /platform/build/building/
  - badge: AI 编程助手与自动化
    title: 零漂移 Schema 与符号索引
    description: 文档站直接暴露 llms.txt、llms-full.txt、api-index.json 与 app.schema.json，便于 IDE Agent 精准生成合规代码。
    cta: 查看导出符号表
    link: /reference/api-index/
  - badge: 设备用户与测试
    title: 真机操作、网页管理与官方应用
    description: 了解设备按键与手势、Web Portal 传书装应用、内容看板导入导出与 TF 卡固件更新流程。
    cta: 阅读设备手册
    link: /getting-started/user/user-guide/
sections:
  - title: 开始使用
    link: /getting-started/
    description: 区分动态应用开发者与固件开发者的双轨入门教程、核心概念及设备管理。
    links:
      - text: 应用开发快速开始（epd-app-sdk）
        link: /getting-started/quick-start/
      - text: 固件编译与首次烧录
        link: /getting-started/getting-started/
      - text: 平台核心概念
        link: /getting-started/core-concepts/
      - text: 设备连接与网页管理
        link: /getting-started/device-management/
  - title: 应用开发
    link: /guides/
    description: 按任务组织的实战指南：生命周期、界面缩放、内存准入、多语言、平台服务与模板示例。
    links:
      - text: 应用生命周期与后台服务
        link: /guides/development/application-lifecycle/
      - text: 应用内存与资源准入
        link: /guides/development/application-memory/
      - text: AI 与语音服务接入
        link: /guides/services/ai-services/
      - text: 示例与模板源码索引
        link: /guides/examples/
  - title: 接口参考
    link: /reference/
    description: 与源码和固件导出表保持同步的 C API、应用清单、.sap 规范与 Portal HTTP API。
    links:
      - text: 平台接口总览与导出规则
        link: /reference/api-reference/
      - text: 自动生成导出符号索引
        link: /reference/api-index/
      - text: 应用清单（app.json）与 Schema
        link: /reference/app-manifest/
      - text: 设备 Portal HTTP API
        link: /reference/portal-api/
  - title: 系统架构
    link: /architecture/
    description: 多核异构分工（HCPU/ACPU/LCPU）、HCPU 本地光栅化与 L8 旁路刷新、记账内存模型、ADR 决策与计算组件协议。
    links:
      - text: 系统架构总览
        link: /architecture/architecture/
      - text: 显示快路径、输入与调度
        link: /architecture/display-input/
      - text: 架构决策记录（ADR-001 ~ 009）
        link: /architecture/decisions/
      - text: 计算组件协议
        link: /architecture/components/document/
  - title: 调试与排错
    link: /troubleshooting/
    description: 构建变体调试矩阵、epd_boot 启动横幅、脱敏诊断采集、安装错误码与崩溃符号还原。
    links:
      - text: 日常调试与构建变体
        link: /troubleshooting/development-debugging/
      - text: 问题排查与安装错误码字典
        link: /troubleshooting/troubleshooting/
      - text: 崩溃取证与符号还原
        link: /troubleshooting/dynamic-app-debugging/
      - text: 常见问题（FAQ）
        link: /troubleshooting/faq/
  - title: 固件与构建
    link: /platform/
    description: 完整 SCons 构建配置、一键发布与社区包离线验签、平台扩展规范与贡献指南。
    links:
      - text: 固件与应用构建指南
        link: /platform/build/building/
      - text: 构建配置与分区表
        link: /platform/build/build-configuration/
      - text: 版本发布与配套打包
        link: /platform/build/release/
      - text: 扩展平台能力与导出规范
        link: /platform/contributing/platform-development/
---

<DocumentationHome />
