import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { docsRoot, repositoryRoot, listFiles, posix } from './catalog.mjs';

const INCLUDE_TREES = [
  'src/platform',
  'src/ui/platform',
  'src/services',
  'src/services/net',
  'components/compute/include'
];

const EXCLUDED_HEADER_NAMES = new Set([
  'epd_audio_alloc.h',
  'epd_audio_control_alloc.h',
  'epd_wlan_alloc.h',
  'app_installer_io.h',
  'app_package_io.h',
  'epd_svg.h'
]);

const EXCLUDED_SOURCE_FILES = new Set([
  'src/platform/epd_svg.c'
]);

const EXTRA_HEADERS = [
  'src/ui/ui_settings.h',
  'src/ui/apps/app_files.h',
  'src/ui/apps/ui_ai_settings.h',
  'src/ui/apps/ui_speech_settings.h'
];

const HEADER_GROUPS = [
  {
    title: '应用入口、界面控件、输入与显示',
    headers: [
      'src/ui/platform/epd_app.h',
      'src/ui/platform/epd_widget.h',
      'src/ui/platform/epd_ui_scale.h',
      'src/ui/platform/epd_input.h',
      'src/ui/platform/epd_keyboard.h',
      'src/ui/platform/epd_locale.h',
      'src/ui/platform/epd_i18n.h',
      'src/ui/platform/epd_lock.h',
      'src/ui/platform/epd_system.h',
      'src/ui/platform/epd_sound.h',
      'src/ui/platform/epd_refresh.h',
      'src/ui/platform/epd_render_profile.h',
      'src/ui/platform/app_content.h',
      'src/ui/platform/app_image.h',
      'src/ui/platform/epd_app_library.h',
      'src/platform/epd_file_picker.h',
      'src/platform/epd_date_picker.h',
      'src/platform/epd_calendar.h',
      'src/platform/epd_image.h',
      'src/ui/ui_settings.h',
      'src/ui/apps/app_files.h',
      'src/ui/apps/ui_ai_settings.h',
      'src/ui/apps/ui_speech_settings.h'
    ]
  },
  {
    title: '字体与阅读模型',
    headers: [
      'src/ui/platform/epd_app_font.h',
      'src/ui/platform/epd_reader_font.h',
      'src/ui/platform/epd_reader_model.h',
      'src/services/reading_font.h'
    ]
  },
  {
    title: '内存管理、资源准入、受管操作与冷状态',
    headers: [
      'src/platform/epd_memory.h',
      'src/platform/epd_memory_manager.h',
      'src/platform/app_memory_pressure.h',
      'src/platform/epd_resource.h',
      'src/platform/epd_resource_runtime.h',
      'src/platform/epd_operation.h',
      'src/platform/epd_operation_runtime.h',
      'src/platform/epd_activity_work.h',
      'src/platform/epd_cold_state.h',
      'src/platform/epd_cold_runtime.h',
      'src/platform/epd_cold_budget.h',
      'src/ui/platform/app_memory.h'
    ]
  },
  {
    title: '后台服务、存储、时间与系统能力',
    headers: [
      'src/services/app_service.h',
      'src/services/app_background.h',
      'src/services/storage.h',
      'src/services/storage_file.h',
      'src/services/system_time.h',
      'src/services/frontlight.h',
      'src/platform/epd_reminder.h',
      'src/ui/platform/app_package.h'
    ]
  },
  {
    title: '网络、AI、语音、音频与异构计算',
    headers: [
      'src/services/net/network.h',
      'src/platform/epd_ai.h',
      'src/platform/epd_speech.h',
      'src/platform/epd_record.h',
      'src/platform/epd_pcm_output.h',
      'src/platform/epd_tls_config.h',
      'src/platform/epd_compute.h',
      'components/compute/include/epd_compute_pipe.h',
      'components/compute/include/epd_compute_protocol.h'
    ]
  }
];

export const BASELINE_FIRMWARE_RTM_TOTAL = 1570;

export function readMainElfRtmInfo() {
  const elfPath = path.join(repositoryRoot, 'project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf');
  if (!fs.existsSync(elfPath)) return null;
  const buf = fs.readFileSync(elfPath);
  if (buf.length < 52 || buf.readUInt32BE(0) !== 0x7f454c46) return null;
  const shoff = buf.readUInt32LE(32);
  const shentsize = buf.readUInt16LE(46);
  const shnum = buf.readUInt16LE(48);
  let symtab = null;
  for (let i = 0; i < shnum; i++) {
    const off = shoff + i * shentsize;
    if (buf.readUInt32LE(off + 4) === 2) {
      symtab = {
        offset: buf.readUInt32LE(off + 16),
        size: buf.readUInt32LE(off + 20),
        link: buf.readUInt32LE(off + 24)
      };
      break;
    }
  }
  if (!symtab) return null;
  const strOff = buf.readUInt32LE(shoff + symtab.link * shentsize + 16);
  const readStr = (idx) => {
    const end = buf.indexOf(0, strOff + idx);
    return buf.toString('ascii', strOff + idx, end === -1 ? buf.length : end);
  };
  let startAddr = null;
  let endAddr = null;
  let hasInputTestExport = false;
  for (let pos = symtab.offset; pos + 16 <= symtab.offset + symtab.size; pos += 16) {
    const name = readStr(buf.readUInt32LE(pos));
    const val = buf.readUInt32LE(pos + 4);
    if (name === '__rtmsymtab_start') startAddr = val;
    else if (name === '__rtmsymtab_end') endAddr = val;
    else if (name === '__rtmsym_epd_reader_timing_wait_page_name') hasInputTestExport = true;
  }
  if (startAddr === null || endAddr === null || endAddr < startAddr) return null;
  return { total: (endAddr - startAddr) / 8, hasInputTestExport };
}

export { INCLUDE_TREES, EXTRA_HEADERS, EXCLUDED_HEADER_NAMES };

function isExcludedHeader(fileName) {
  return EXCLUDED_HEADER_NAMES.has(fileName) || fileName.endsWith('_internal.h');
}

function stripComments(source) {
  return source.replace(/\/\*[\s\S]*?\*\//g, ' ').replace(/\/\/[^\n]*/g, ' ');
}

function stripNonDeclarations(source) {
  let text = stripComments(source);
  // Strip #ifdef __cplusplus extern "C" { / } #endif guards so brace stripping does not swallow entire headers
  text = text.replace(/^[ \t]*#[ \t]*ifdef\s+__cplusplus[\s\S]*?^[ \t]*#[ \t]*endif\b[^\n]*/gm, '');
  // Strip #define macro directives (including backslash-continued lines)
  text = text.replace(/^[ \t]*#[ \t]*define\b(?:[^\n\\]|\\(?:\r?\n|.))*/gm, '');
  // Strip brace-enclosed bodies (inline functions, struct/enum bodies)
  let out = '';
  let depth = 0;
  for (let i = 0; i < text.length; i++) {
    const ch = text[i];
    if (ch === '{') {
      depth++;
      out += ' ';
    } else if (ch === '}') {
      if (depth > 0) depth--;
      out += ' ';
    } else if (depth === 0) {
      out += ch;
    }
  }
  return out;
}

function stripTestOnlyBlocks(source) {
  // Remove exports compiled only under EPD_INPUT_TEST_ENABLED
  return source.replace(
    /^[ \t]*#\s*if\s+(?:defined\s*\(\s*EPD_INPUT_TEST_ENABLED\s*\)(?:\s*&&\s*EPD_INPUT_TEST_ENABLED)?|EPD_INPUT_TEST_ENABLED)\b[\s\S]*?^[ \t]*#\s*endif\b[^\n]*/gm,
    ''
  );
}

function includeHint(rel) {
  if (rel.startsWith('src/ui/platform/')) return `platform/${path.basename(rel)}`;
  if (rel.startsWith('src/platform/')) return `platform/${path.basename(rel)}`;
  if (rel.startsWith('src/services/net/')) return `services/net/${path.basename(rel)}`;
  if (rel.startsWith('src/services/')) return `services/${path.basename(rel)}`;
  if (rel.startsWith('src/ui/apps/')) return `apps/${path.basename(rel)}`;
  if (rel.startsWith('src/ui/')) return path.basename(rel);
  if (rel.startsWith('components/compute/include/')) return path.basename(rel);
  return rel;
}

function collectRtmExports() {
  const all = new Set();
  const byTree = { src: new Set(), components: new Set() };
  const runtimeAuto = { cjson: [], libc: [], lvgl: [] };
  // Do NOT anchor to line start: a single line may contain multiple RTM_EXPORT(...) calls.
  const rtmPattern = /\bRTM_EXPORT\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)/g;
  const runtimeFile = path.join(repositoryRoot, 'src/ui/platform/app_runtime_exports.c');

  for (const tree of ['src', 'components']) {
    const rootDir = path.join(repositoryRoot, tree);
    if (!fs.existsSync(rootDir)) continue;
    for (const file of listFiles(rootDir)) {
      if (!file.endsWith('.c')) continue;
      const rel = posix(path.relative(repositoryRoot, file));
      if (EXCLUDED_SOURCE_FILES.has(rel)) continue;
      const cleaned = stripTestOnlyBlocks(stripComments(fs.readFileSync(file, 'utf8')));
      for (const match of cleaned.matchAll(rtmPattern)) {
        all.add(match[1]);
        byTree[tree].add(match[1]);
      }
    }
  }

  if (fs.existsSync(runtimeFile)) {
    const lines = fs.readFileSync(runtimeFile, 'utf8').split(/\r?\n/);
    let bucket = null;
    for (const line of lines) {
      if (line.includes('cJSON public helpers')) bucket = 'cjson';
      else if (line.includes('libc / POSIX / math')) bucket = 'libc';
      else if (line.includes('LVGL v9 public APIs')) bucket = 'lvgl';
      for (const match of line.matchAll(rtmPattern)) {
        if (bucket) runtimeAuto[bucket].push(match[1]);
      }
    }
  }

  return {
    all: [...all].sort(),
    srcCount: byTree.src.size,
    componentsCount: byTree.components.size,
    runtimeAuto: {
      cjson: runtimeAuto.cjson.sort(),
      libc: runtimeAuto.libc.sort(),
      lvgl: runtimeAuto.lvgl.sort()
    }
  };
}

function collectPrivateBlocked() {
  const scriptPath = path.join(repositoryRoot, 'tools/check_app_imports.py');
  if (!fs.existsSync(scriptPath)) return [];
  const text = fs.readFileSync(scriptPath, 'utf8');
  const block = text.match(/PRIVATE_MEMORY_IMPORTS\s*=\s*frozenset\(\{([\s\S]*?)\}\)/);
  if (!block) return [];
  return [...block[1].matchAll(/'([A-Za-z_][A-Za-z0-9_]*)'/g)].map((m) => m[1]).sort();
}

function collectPublicHeaders() {
  const headers = [];
  for (const relDir of INCLUDE_TREES) {
    const absDir = path.join(repositoryRoot, relDir);
    if (!fs.existsSync(absDir)) continue;
    for (const entry of fs.readdirSync(absDir, { withFileTypes: true })) {
      if (entry.isFile() && entry.name.endsWith('.h') && !isExcludedHeader(entry.name)) {
        headers.push(posix(path.join(relDir, entry.name)));
      }
    }
  }
  for (const relFile of EXTRA_HEADERS) {
    if (fs.existsSync(path.join(repositoryRoot, relFile)) && !isExcludedHeader(path.basename(relFile))) {
      headers.push(relFile);
    }
  }
  return [...new Set(headers)].sort();
}

export function extractAppSchema() {
  const schemaPath = path.join(repositoryRoot, 'tools/app.schema.json');
  return JSON.parse(fs.readFileSync(schemaPath, 'utf8'));
}

export function buildApiData() {
  const { all, srcCount, componentsCount, runtimeAuto } = collectRtmExports();
  const exportedSet = new Set(all);
  const blocked = collectPrivateBlocked();
  const blockedSet = new Set(blocked);
  const headers = collectPublicHeaders();
  const fnPattern = /\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g;
  const externObjPattern = /\bextern\b[^;]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*;/g;

  const headerMap = {};
  const indexed = new Set();
  for (const rel of headers) {
    const text = stripNonDeclarations(stripTestOnlyBlocks(fs.readFileSync(path.join(repositoryRoot, rel), 'utf8')));
    const foundInFile = new Set();
    for (const m of text.matchAll(fnPattern)) {
      if (exportedSet.has(m[1]) && !blockedSet.has(m[1])) foundInFile.add(m[1]);
    }
    for (const m of text.matchAll(externObjPattern)) {
      if (exportedSet.has(m[1]) && !blockedSet.has(m[1])) foundInFile.add(m[1]);
    }
    const syms = [...foundInFile].sort();
    if (syms.length) {
      headerMap[rel] = syms;
      for (const sym of syms) indexed.add(sym);
    }
  }

  const elfInfo = readMainElfRtmInfo();
  const firmwareRtmTotal = elfInfo && !elfInfo.hasInputTestExport
    ? elfInfo.total
    : BASELINE_FIRMWARE_RTM_TOTAL;

  return {
    schema_version: 2,
    abi: 2,
    firmware_rtm_total: firmwareRtmTotal,
    exported_repo_total: all.length,
    exported_src_total: srcCount,
    exported_components_total: componentsCount,
    indexed_in_platform_headers: indexed.size,
    runtime_auto_exports: {
      total: runtimeAuto.cjson.length + runtimeAuto.libc.length + runtimeAuto.lvgl.length,
      cjson: runtimeAuto.cjson,
      libc: runtimeAuto.libc,
      lvgl: runtimeAuto.lvgl
    },
    private_blocked: blocked,
    headers: headerMap
  };
}

function groupLvglByPrefix(symbols) {
  const buckets = new Map();
  for (const sym of symbols) {
    const parts = sym.split('_');
    const prefix = parts.length >= 3 ? `${parts[0]}_${parts[1]}_*` : sym;
    if (!buckets.has(prefix)) buckets.set(prefix, []);
    buckets.get(prefix).push(sym);
  }
  return [...buckets.entries()].sort((a, b) => a[0].localeCompare(b[0]));
}

export function renderApiIndexMarkdown(data) {
  const lines = [
    '---',
    'title: "导出符号与头文件索引"',
    'description: "由文档构建流水线直接从仓库公开头文件、src/ 与 components/ RTM 导出表自动生成的零漂移符号索引。"',
    '---',
    '',
    '# 导出符号与头文件索引',
    '',
    '本页由 `docs/scripts/gen-api-index.mjs` 在构建阶段直接从平台公开头文件、`src/` 与 `components/` 的 `RTM_EXPORT` 声明及 `tools/check_app_imports.py` 自动生成，确保与固件真实导出契约零漂移。机器可读 JSON 版本同步发布于 `/api-index.json`。',
    '',
    '::: info 与完整 `main.elf` 导出表的关系',
    `本页统计仅扫描本仓库跟踪源码（\`src/\` + \`components/\`），以便在无 \`SiFli-SDK\` 固件构建产物的 CI 环境中可确定性复现。完整链接后的固件 \`main.elf\`（以及独立 \`epd-app-sdk\` 内的 \`firmware/exports.json\`）除本页符号外，还包含 RT-Thread 内核与 SiFli-SDK 导出的底层符号（当前目标板 \`RTMSymTab\` 总计 **${(data.firmware_rtm_total || BASELINE_FIRMWARE_RTM_TOTAL).toLocaleString('en-US')}** 项）。其中 \`src/ui/platform/epd_app.c\` 导出的 \`lv_log_add\` 在 \`RELEASE_SLIM=1\` 变体中因关闭 \`CONFIG_LV_USE_LOG\` 而不可用；最终构建与 Stage B 预检均以配套固件的 \`exports.json\` / \`main.elf\` 为准。`,
    ':::',
    '',
    '## 统计概览',
    '',
    '| 指标 | 数量 | 说明 |',
    '| --- | ---: | --- |',
    `| 仓库 \`RTM_EXPORT\` 导出符号（\`src/\` + \`components/\`） | **${data.exported_repo_total}** | \`src/\` ${data.exported_src_total} 项 + \`components/\` ${data.exported_components_total} 项（其中 \`epd_compute_pipe.h\` 10 项，其余 ${data.exported_components_total - 10} 项为仓内计算组件客户端导出；已排除未编译源与测试门控符号） |`,
    `| 平台公开头文件可调用 API | **${data.indexed_in_platform_headers}** | 分布于 **${Object.keys(data.headers).length}** 个已镜像的公开 \`.h\` 头文件（含 \`epd_compute_pipe.h\` 与外部数据符号） |`,
    `| 运行库增量自动导出（\`app_runtime_exports.c\`） | **${data.runtime_auto_exports.total}** | cJSON ${data.runtime_auto_exports.cjson.length} + libc/POSIX/math ${data.runtime_auto_exports.libc.length} + LVGL v9 ${data.runtime_auto_exports.lvgl.length}（其余核心 LVGL/cJSON 符号由平台其他 \`.c\` 导出） |`,
    `| 禁止导入的平台私有内存原语（\`PRIVATE_MEMORY_IMPORTS\`） | **${data.private_blocked.length}** | 平台内部记账结算与受信任上下文原语，构建期与 Stage B 预检强制拦截 |`,
    '',
    '## 平台公开头文件导出表',
    ''
  ];

  const emittedHeaders = new Set();
  for (const group of HEADER_GROUPS) {
    const present = group.headers.filter((h) => data.headers[h]?.length);
    if (!present.length) continue;
    lines.push(`### ${group.title}`, '');
    for (const rel of present) {
      emittedHeaders.add(rel);
      const syms = data.headers[rel];
      lines.push(`#### \`${includeHint(rel)}\`（${syms.length}）`, '');
      lines.push(`源码：\`${rel}\``, '');
      lines.push(syms.map((s) => `\`${s}\``).join(' · '), '');
    }
  }

  const remaining = Object.keys(data.headers).filter((h) => !emittedHeaders.has(h)).sort();
  if (remaining.length) {
    lines.push('### 其他公开头文件', '');
    for (const rel of remaining) {
      const syms = data.headers[rel];
      lines.push(`#### \`${includeHint(rel)}\`（${syms.length}）`, '');
      lines.push(`源码：\`${rel}\``, '');
      lines.push(syms.map((s) => `\`${s}\``).join(' · '), '');
    }
  }

  lines.push(
    '## 运行库增量自动导出表（`app_runtime_exports.c`）',
    '',
    `以下符号由 \`tools/gen_platform_exports.py\` 自动维护，零代码膨胀复用主固件已链接地址。**注意**：本表仅列示增量自动导出的 ${data.runtime_auto_exports.total} 项；常用核心接口（如 \`lv_label_create\`、\`lv_obj_set_pos\`、\`cJSON_Delete\`、\`cJSON_GetObjectItemCaseSensitive\` 等）已由 \`src/ui/platform/epd_app.c\` 等核心模块直接导出，完整运行库可用清单以 \`epd-app-sdk/firmware/exports.json\` 为准。`,
    '',
    `### cJSON 增量导出（${data.runtime_auto_exports.cjson.length}）`,
    '',
    data.runtime_auto_exports.cjson.map((s) => `\`${s}\``).join(' · '),
    '',
    `### libc / POSIX / 数学库增量导出（${data.runtime_auto_exports.libc.length}）`,
    '',
    data.runtime_auto_exports.libc.map((s) => `\`${s}\``).join(' · '),
    '',
    `### LVGL v9 增量导出（${data.runtime_auto_exports.lvgl.length}）`,
    '',
    '| 符号前缀 | 数量 | 导出符号 |',
    '| --- | ---: | --- |'
  );

  for (const [prefix, syms] of groupLvglByPrefix(data.runtime_auto_exports.lvgl)) {
    lines.push(`| \`${prefix}\` | ${syms.length} | ${syms.map((s) => `\`${s}\``).join(' ')} |`);
  }

  lines.push(
    '',
    `## 禁止导入的私有内存符号（${data.private_blocked.length}）`,
    '',
    '以下符号属于平台内部记账结算与受信任上下文原语，动态应用禁止导入（构建期 `check_app_imports.py`、社区验包 `check_community_sap.py` 与设备端 Stage B 预检均会返回 `missing_import` 拒绝）：',
    '',
    data.private_blocked.map((s) => `\`${s}\``).join(' · '),
    '',
    '## 相关文档',
    '',
    '- [平台接口总览与导出规则](api-reference.md)',
    '- [SAP 安装包格式与预检](sap-format.md)',
    '- [扩展平台能力与导出规范](../contributing/platform-development.md)',
    ''
  );

  return lines.join('\n');
}

export function syncApiIndex({ writeMarkdown = true } = {}) {
  const data = buildApiData();
  if (writeMarkdown) {
    const outPath = path.join(docsRoot, 'content/reference/api-index.md');
    const next = renderApiIndexMarkdown(data);
    const prev = fs.existsSync(outPath) ? fs.readFileSync(outPath, 'utf8') : '';
    if (prev !== next) fs.writeFileSync(outPath, next, 'utf8');
  }
  return data;
}

if (process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href) {
  const data = syncApiIndex({ writeMarkdown: true });
  console.log(
    `Synced api-index.md: ${data.exported_repo_total} repo exports (${data.exported_src_total} src + ${data.exported_components_total} components), ` +
    `${data.indexed_in_platform_headers} platform header APIs across ${Object.keys(data.headers).length} headers, ` +
    `${data.runtime_auto_exports.total} runtime auto exports, ${data.private_blocked.length} private blocked.`
  );
}
