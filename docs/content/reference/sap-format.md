---
title: "SAP 安装包格式与预检"
description: ".sap 归档二进制帧结构、files.sha256 索引规范、设备端 Stage B 流式 ELF32 符号预检及零工具链校验工具。"
---

# SAP 安装包格式与预检

`.sap` 是 SiFli-EPD-Platform 动态应用的单一分发归档格式（当前版本 `1`），所有整数字段采用**小端字节序**，文件内容不压缩以降低设备端安装时的 CPU 与内存开销。

- 打包实现：[tools/package_app.py](../../../tools/package_app.py)
- 离线校验器：[tools/check_community_sap.py](../../../tools/check_community_sap.py)
- 设备端解析与预检：[src/ui/platform/app_sap.c](../../../src/ui/platform/app_sap.c)、[src/ui/platform/app_package.c](../../../src/ui/platform/app_package.c)、[src/ui/platform/app_installer.c](../../../src/ui/platform/app_installer.c)

## 一、二进制归档格式

### 归档头（32 字节，`<8sIIQQ`）

| 偏移 | 长度 | 字段 | 值与约束 |
| --- | --- | --- | --- |
| `0` | 8 | `magic` | `SIFLSAP\0`（7 字节 ASCII 加 1 字节 `0x00`） |
| `8` | 4 | `version` | `1` |
| `12` | 4 | `file_count` | 文件记录总数（`2`～`8192`，含 `app.json` 与 `files.sha256`） |
| `16` | 8 | `total_bytes` | 整个 `.sap` 文件总字节数，须与实际长度精确一致（上限 1 GiB） |
| `24` | 8 | `reserved` | `0` |

### 文件记录（48 字节头 `<HHQ32sI` + 路径 + 载荷）

每条记录紧接存放固定头、UTF-8 路径字节与文件原始内容，无对齐填充：

| 偏移 | 长度 | 字段 | 值与约束 |
| --- | --- | --- | --- |
| `0` | 2 | `path_bytes` | 路径 UTF-8 字节长度（不含结尾 `\0`，上限 159 字节） |
| `2` | 2 | `flags` | `0` |
| `4` | 8 | `file_bytes` | 载荷字节数 |
| `12` | 32 | `sha256` | 载荷原始 32 字节 SHA-256 摘要 |
| `44` | 4 | `reserved` | `0` |

### 规范记录顺序与 `files.sha256`

1. **记录 0 固定为 `app.json`**：包含打包生成的完整清单（见 [应用清单（app.json）](app-manifest.md#打包自动生成字段)）。
2. **记录 1 固定为 `files.sha256`**：覆盖全部载荷文件（不含 `app.json` 与自身），每行格式为 `<64位小写hex>  <相对路径>\n`（两个 ASCII 空格 + LF 换行），路径唯一并按 UTF-8 字节序严格递增；清单中的 `files_sha256` 即为该文件的 SHA-256。
3. **记录 2 及以后**：与 `files.sha256` 一一对应，按路径 UTF-8 字节序严格递增排列（通常含 `<id>.so`、可选 `icon.ezip`、可选 `codecs/<lib>.so` 与 `res/...`）。

### 路径与容量约束

- 归档总长上限 **1 GiB**，记录数上限 **8192**，`app.json` 上限 **64 KiB**，`files.sha256` 上限为 `8192 × (160 + 67)` 字节（`EPD_PACKAGE_PATH_MAX = 160`）。
- 路径必须为使用 `/` 分隔的相对路径，最多 159 UTF-8 字节、8 层目录；禁止空段、`.`、`..`、控制字符、`\` 及 `:<>"|?*`，段尾禁止空格或点；拒绝符号链接与 Windows 重解析点。
- **注意**：格式容量上限不等于设备实际可用空间；内部 Flash LittleFS 总容量为 **4.375 MiB**，安装时目标卷需同时容纳暂存目录 `.app-install` 与既有文件，大体积应用建议安装到 TF 卡。

## 二、设备端两阶段预检与安全提交

为避免坏包或不兼容包打断正在运行的旧版本应用，设备安装器按**“先验证、后停旧、原子发布”**执行：

```text
上传/选取 .sap
  ├─ Stage A（元信息预检）：校验归档头、app.json 基础结构、abi=2、package_format=1、target 匹配与卷冲突
  │     （注：volume_conflict 由 Portal 层 portal_package.c 在提交安装任务前返回结构化错误码）
  ├─ 暂存解包：边流式写入 .app-install 边计算 32 KiB 缓冲 SHA-256，核对 files.sha256 与完整清单字段（含 sleep_cover / widgets）
  ├─ Stage B（流式 ELF32 符号预检，此时旧应用仍在运行）：
  │     • 校验 <id>.so 及所有 codecs/<lib>.so 为 ARM32 小端共享 ELF
  │     • 扫描 SHT_REL 中全部 st_shndx==0 且非 STB_LOCAL 的未定义重定位（包含 STB_WEAK），
  │       拦截 32 个私有内存符号并逐一核对内核 __rtmsymtab
  │     • 扫描主模块 SHT_DYNSYM，验证必选入口 app_main、epd_app_info（background:true 时含 epd_app_background）
  ├─ 停旧准备：仅在 Stage A & B 全部通过后请求退出旧应用页面与后台服务（超时 35 秒）
  └─ 事务发布：stage_data() 准备数据迁移 → 仅更新或跨卷迁移时落盘 app-transaction.bin → 旧目录改名 .app-old →
                .app-install 原子发布为 apps/<id>（code_committed=true）→ publish_data() → 清理备份与缓存
```

任一阶段失败均返回结构化 `reason_code`（如 `wrong_target`、`missing_import` 并附带精确的 `missing_symbol`），详细排障对照见 [问题排查与安装错误码字典](../troubleshooting/troubleshooting.md#二安装错误码字典reason_code)。

## 三、零工具链离线验证（本地与社区 CI）

`tools/check_community_sap.py` 采用纯 Python 实现 ARM ELF32 节表与重定位解析，与设备端 RT-Thread `dlelf.c` 和 Stage B 预检语义完全对齐，**无需安装 ARM GCC 或 SiFli-SDK** 即可在任意 CI 环境中验证待分发的 `.sap` 包：

```powershell
# 仅验证包格式、SHA-256、清单约束、私有符号黑名单与入口符号
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap"

# 在解压后的独立 epd-app-sdk 目录下针对 firmware/exports.json 与目标板执行完整核验
python tools/check_community_sap.py "C:/work/my app/output/myapp.sap" `
  --exports firmware/exports.json `
  --target sf32lb57-epd-gyd7n6_hcpu
```

校验成功退出码为 `0` 并输出 JSON 报告（含 `archive_sha256`、`installed_bytes` 与各模块 `load_bytes`、`import_count`）；失败退出码为 `1` 并返回具体 `error` 原因。

## 相关文档

- [应用清单（app.json）](app-manifest.md)
- [设备 Portal HTTP API](portal-api.md)
- [应用运行时与安装事务](../architecture/application-runtime.md)
- [问题排查与安装错误码字典](../troubleshooting/troubleshooting.md)
