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
  'epd_shared_service.h',
  'frontlight_store.h',
  'sound_tone.h',
  'sound_tone_decode.h',
  'system_reset.h',
  'system_reset_store.h',
  'app_catalog.h',
  'app_icon_cache.h',
  'app_installer_io.h',
  'app_module.h',
  'app_package.h',
  'app_package_io.h',
  'app_sap.h',
  'epd_crash_capture.h',
  'epd_device_id.h',
  'epd_svg.h'
]);

const EXCLUDED_SOURCE_FILES = new Set([
  'src/platform/epd_svg.c'
]);

const EXTRA_HEADERS = [
  'src/boards/frontlight_device.h',
  'src/ui/ui_settings.h',
  'src/ui/apps/app_files.h',
  'src/ui/apps/ui_ai_settings.h',
  'src/ui/apps/ui_speech_settings.h'
];

const HEADER_GROUPS = [
  {
    title: '应用入口、界面控件、输入与显示',
    titleEn: 'App Entry, UI Widgets, Input & Display',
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
    titleEn: 'Fonts & Reader Model',
    headers: [
      'src/ui/platform/epd_app_font.h',
      'src/ui/platform/epd_reader_font.h',
      'src/ui/platform/epd_reader_model.h',
      'src/services/reading_font.h'
    ]
  },
  {
    title: '内存管理、资源准入、受管操作与冷状态',
    titleEn: 'Memory Governance, Resource Admission, Managed Operations & Cold State',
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
    titleEn: 'Background Services, Storage, Time & System Capabilities',
    headers: [
      'src/services/app_service.h',
      'src/services/app_background.h',
      'src/services/storage.h',
      'src/services/storage_file.h',
      'src/services/system_time.h',
      'src/services/frontlight.h',
      'src/platform/epd_reminder.h',
      'src/ui/platform/epd_pkg_service.h',
      'src/ui/platform/app_package.h'
    ]
  },
  {
    title: '网络、蓝牙、AI、语音、音频与异构计算',
    titleEn: 'Networking, Bluetooth, AI, Speech, Audio & Heterogeneous Compute',
    headers: [
      'src/services/net/network.h',
      'src/platform/epd_bt_hid.h',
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

export const FIRMWARE_EXPORTS_BASELINE_PATH = path.join(docsRoot, 'data/firmware-exports-baseline.json');
export const CI_HCPU_COMPILE_PROFILE_PATH = path.join(docsRoot, 'data/ci-hcpu-compile-profile.json');

function sanitizeRtuaForCiProfile(rtuaText) {
  const repoPosix = posix(repositoryRoot).replace(/\/+$/, '');
  const strRe = /^(\s*)(["'])([^"']+)\2(\s*,?\s*)$/;
  const out = [];
  for (const line of rtuaText.split(/\r?\n/)) {
    const m = line.match(strRe);
    if (m) {
      const [, indent, quote, val, tail] = m;
      const norm = val.replace(/\\/g, '/');
      const low = norm.toLowerCase();
      let sdkIdx = -1;
      for (const marker of ['/sifli-sdk/', '/sifli_sdk/']) {
        const pos = low.indexOf(marker);
        if (pos !== -1) {
          sdkIdx = pos + marker.length;
          break;
        }
      }
      if (sdkIdx !== -1) {
        out.push(`${indent}${quote}/sifli-sdk/${norm.slice(sdkIdx).replace(/^\/+/, '')}${quote}${tail}`);
        continue;
      }
      if (low.startsWith(repoPosix.toLowerCase() + '/')) {
        const rel = norm.slice(repoPosix.length + 1);
        if (!rel.startsWith('project/build_')) {
          out.push(`${indent}${quote}/repo/${rel}${quote}${tail}`);
        }
        continue;
      }
      if (/^(?:[A-Za-z]:\/|\/(?:Users|home|mnt)\/)/i.test(norm)) {
        continue;
      }
    }
    out.push(line);
  }
  return out.join('\n').trimEnd() + '\n';
}

function buildCiHcpuCompileProfile() {
  const fwDir = path.join(repositoryRoot, 'project/build_sf32lb57-epd-gyd7n6_hcpu');
  const required = ['app-profile.json', 'rtua.py', 'rtconfig.h', 'cconfig.h', 'ptab.h', 'custom_mem_map.h', 'epd_app_profile.h'];
  if (!required.every((name) => fs.existsSync(path.join(fwDir, name)))) return null;
  const profile = JSON.parse(fs.readFileSync(path.join(fwDir, 'app-profile.json'), 'utf8'));
  const generatedHeaders = {};
  for (const h of ['rtconfig.h', 'cconfig.h', 'ptab.h', 'custom_mem_map.h', 'epd_app_profile.h']) {
    let content = fs.readFileSync(path.join(fwDir, h), 'utf8').replace(/\r\n/g, '\n');
    if (h === 'rtconfig.h') {
      content = content.replace(/^#\s*define\s+RT_LWIP_(?:IP|GW|DNS)ADDR\b[^\n]*\n?/gm, '');
    }
    generatedHeaders[h] = content;
  }
  return {
    schema_version: 1,
    board: profile.board || 'sf32lb57-epd-gyd7n6_hcpu',
    module_cflags: profile.module_cflags || '',
    rtua_py: sanitizeRtuaForCiProfile(fs.readFileSync(path.join(fwDir, 'rtua.py'), 'utf8')),
    generated_headers: generatedHeaders
  };
}

export function readFirmwareExportsBaseline() {
  if (!fs.existsSync(FIRMWARE_EXPORTS_BASELINE_PATH)) return null;
  return JSON.parse(fs.readFileSync(FIRMWARE_EXPORTS_BASELINE_PATH, 'utf8'));
}

export function readMainElfRtmInfo() {
  const fwDir = path.join(repositoryRoot, 'project/build_sf32lb57-epd-gyd7n6_hcpu');
  const elfPath = path.join(fwDir, 'main.elf');
  if (!fs.existsSync(elfPath)) return null;
  const buf = fs.readFileSync(elfPath);
  if (buf.length < 52 || buf.readUInt32BE(0) !== 0x7f454c46) return null;
  const shoff = buf.readUInt32LE(32);
  const shentsize = buf.readUInt16LE(46);
  const shnum = buf.readUInt16LE(48);
  const sections = [];
  for (let i = 0; i < shnum; i++) {
    const off = shoff + i * shentsize;
    sections.push({
      type: buf.readUInt32LE(off + 4),
      addr: buf.readUInt32LE(off + 12),
      offset: buf.readUInt32LE(off + 16),
      size: buf.readUInt32LE(off + 20),
      link: buf.readUInt32LE(off + 24)
    });
  }
  const symtab = sections.find((s) => s.type === 2);
  if (!symtab || !sections[symtab.link]) return null;
  const strOff = sections[symtab.link].offset;
  const readCString = (fileOff) => {
    const end = buf.indexOf(0, fileOff);
    return buf.toString('ascii', fileOff, end === -1 ? buf.length : end);
  };
  const vmaToFile = (vma) => {
    const sec = sections.find((s) => s.type === 1 && vma >= s.addr && vma < s.addr + s.size);
    return sec ? sec.offset + (vma - sec.addr) : null;
  };
  let startAddr = null;
  let endAddr = null;
  let hasInputTestExport = false;
  for (let pos = symtab.offset; pos + 16 <= symtab.offset + symtab.size; pos += 16) {
    const name = readCString(strOff + buf.readUInt32LE(pos));
    const val = buf.readUInt32LE(pos + 4);
    if (name === '__rtmsymtab_start') startAddr = val;
    else if (name === '__rtmsymtab_end') endAddr = val;
    else if (name === '__rtmsym_epd_reader_timing_wait_page_name') hasInputTestExport = true;
  }
  if (startAddr === null || endAddr === null || endAddr < startAddr) return null;
  const symbols = [];
  for (let vma = startAddr; vma < endAddr; vma += 8) {
    const entryOff = vmaToFile(vma);
    if (entryOff === null) return null;
    const nameVma = buf.readUInt32LE(entryOff + 4);
    const nameOff = vmaToFile(nameVma);
    if (nameOff === null) return null;
    symbols.push(readCString(nameOff));
  }
  let profile = {};
  const profilePath = path.join(fwDir, 'app-profile.json');
  if (fs.existsSync(profilePath)) {
    try {
      profile = JSON.parse(fs.readFileSync(profilePath, 'utf8'));
    } catch {
      profile = {};
    }
  }
  const sorted = [...new Set(symbols)].sort();
  return {
    total: (endAddr - startAddr) / 8,
    symbols: sorted,
    hasInputTestExport,
    target: profile.board || 'sf32lb57-epd-gyd7n6_hcpu',
    buildId: profile.build_id || '',
    platformCommit: profile.platform_commit || '',
    sdkCommit: profile.sdk_commit || ''
  };
}

export { INCLUDE_TREES, EXTRA_HEADERS, EXCLUDED_HEADER_NAMES, collectPublicHeaders, includeHint };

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

export function buildApiData({ targetExports = undefined } = {}) {
  const { all, srcCount, componentsCount, runtimeAuto } = collectRtmExports();
  const elfInfo = targetExports === undefined ? readMainElfRtmInfo() : null;
  const baseline = targetExports === undefined ? readFirmwareExportsBaseline() : null;
  const effectiveExportsList = targetExports !== undefined
    ? targetExports
    : (elfInfo && !elfInfo.hasInputTestExport ? elfInfo.symbols : (baseline ? baseline.exports : null));
  const targetSet = Array.isArray(effectiveExportsList) ? new Set(effectiveExportsList) : null;

  const sourceExportedSet = new Set(all);
  const blocked = collectPrivateBlocked();
  const blockedSet = new Set(blocked);
  const headers = collectPublicHeaders();
  const fnPattern = /\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g;
  const externObjPattern = /\bextern\b[^;]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*;/g;

  const headerMap = {};
  const indexed = new Set();
  const missingFromTarget = [];
  for (const rel of headers) {
    const text = stripNonDeclarations(stripTestOnlyBlocks(fs.readFileSync(path.join(repositoryRoot, rel), 'utf8')));
    const foundInFile = new Set();
    for (const m of text.matchAll(fnPattern)) {
      if (sourceExportedSet.has(m[1]) && !blockedSet.has(m[1])) foundInFile.add(m[1]);
    }
    for (const m of text.matchAll(externObjPattern)) {
      if (sourceExportedSet.has(m[1]) && !blockedSet.has(m[1])) foundInFile.add(m[1]);
    }
    const syms = [];
    for (const sym of [...foundInFile].sort()) {
      if (targetSet && !targetSet.has(sym)) {
        missingFromTarget.push(`${rel}:${sym}`);
        continue;
      }
      syms.push(sym);
      indexed.add(sym);
    }
    if (syms.length) {
      headerMap[rel] = syms;
    }
  }

  const filterRuntime = (list, bucketName) => list.filter((sym) => {
    if (targetSet && !targetSet.has(sym)) {
      missingFromTarget.push(`app_runtime_exports.c(${bucketName}):${sym}`);
      return false;
    }
    return true;
  });
  const cjsonFiltered = filterRuntime(runtimeAuto.cjson, 'cjson');
  const libcFiltered = filterRuntime(runtimeAuto.libc, 'libc');
  const lvglFiltered = filterRuntime(runtimeAuto.lvgl, 'lvgl');

  if (missingFromTarget.length > 0) {
    throw new Error(
      `Target firmware export baseline is missing ${missingFromTarget.length} public SDK symbol(s) declared in repository sources: ` +
      missingFromTarget.slice(0, 10).join(', ')
    );
  }

  const firmwareRtmTotal = Array.isArray(effectiveExportsList)
    ? effectiveExportsList.length
    : all.length;
  const firmwareTarget = (elfInfo && elfInfo.target) || (baseline && baseline.target) || 'sf32lb57-epd-gyd7n6_hcpu';

  return {
    schema_version: 2,
    abi: 2,
    target: firmwareTarget,
    firmware_rtm_total: firmwareRtmTotal,
    exported_repo_total: all.length,
    exported_src_total: srcCount,
    exported_components_total: componentsCount,
    indexed_in_platform_headers: indexed.size,
    runtime_auto_exports: {
      total: cjsonFiltered.length + libcFiltered.length + lvglFiltered.length,
      cjson: cjsonFiltered,
      libc: libcFiltered,
      lvgl: lvglFiltered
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

export function renderApiIndexMarkdown(data, locale = 'zh') {
  if (locale === 'en') {
    return renderApiIndexMarkdownEn(data);
  }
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
    `本页统计仅扫描本仓库跟踪源码（\`src/\` + \`components/\`），以便在无 \`SiFli-SDK\` 固件构建产物的 CI 环境中可确定性复现。完整链接后的固件 \`main.elf\`（以及独立 \`epd-app-sdk\` 内的 \`firmware/exports.json\` 与文档受控基线 \`docs/data/firmware-exports-baseline.json\`）除本页符号外，还包含 RT-Thread 内核与 SiFli-SDK 导出的底层符号（当前目标板 \`RTMSymTab\` 总计 **${data.firmware_rtm_total.toLocaleString('en-US')}** 项）。其中 \`src/ui/platform/epd_app.c\` 导出的 \`lv_log_add\` 在 \`RELEASE_SLIM=1\` 变体中因关闭 \`CONFIG_LV_USE_LOG\` 而不可用；最终构建与 Stage B 预检均以配套固件的 \`exports.json\` / \`main.elf\` 为准。`,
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

function renderApiIndexMarkdownEn(data) {
  const rtmTotalStr = data.firmware_rtm_total.toLocaleString('en-US');
  const lines = [
    '---',
    'title: "Exported Symbols & Header Index"',
    'description: "Zero-drift symbol index auto-generated by the documentation build pipeline directly from public platform headers and repository RTM_EXPORT declarations."',
    '---',
    '',
    '# Exported Symbols & Header Index',
    '',
    'This page is auto-generated at build time by `docs/scripts/gen-api-index.mjs` directly from public platform headers, `RTM_EXPORT` declarations in `src/` and `components/`, and `tools/check_app_imports.py`, guaranteeing zero drift from the firmware export contract. A machine-readable JSON edition is published simultaneously at `/api-index.json`.',
    '',
    '::: info Relationship to the Full `main.elf` Export Table',
    `The repository-level metrics below scan tracked sources (\`src/\` + \`components/\`) so CI builds remain deterministic without requiring \`SiFli-SDK\` firmware build artifacts. A fully linked firmware \`main.elf\` (as well as \`firmware/exports.json\` inside the standalone \`epd-app-sdk\` and the tracked baseline \`docs/data/firmware-exports-baseline.json\`) additionally includes low-level symbols exported by the RT-Thread kernel and SiFli-SDK (**${rtmTotalStr}** total \`RTMSymTab\` entries on the current target board). Note that \`lv_log_add\` exported in \`src/ui/platform/epd_app.c\` is unavailable in the \`RELEASE_SLIM=1\` variant because \`CONFIG_LV_USE_LOG\` is disabled; final builds and Stage B preflight always validate against the paired firmware's \`exports.json\` / \`main.elf\`.`,
    ':::',
    '',
    '## Summary Metrics',
    '',
    '| Metric | Count | Details |',
    '| --- | ---: | --- |',
    `| Repository \`RTM_EXPORT\` symbols (\`src/\` + \`components/\`) | **${data.exported_repo_total}** | \`src/\` ${data.exported_src_total} + \`components/\` ${data.exported_components_total} (including 10 in \`epd_compute_pipe.h\` and ${data.exported_components_total - 10} in-repo compute client exports; excludes uncompiled sources and test-gated symbols) |`,
    `| Callable APIs in public platform headers | **${data.indexed_in_platform_headers}** | Distributed across **${Object.keys(data.headers).length}** mirrored public \`.h\` headers (including \`epd_compute_pipe.h\` and \`extern\` data symbols) |`,
    `| Incremental runtime auto-exports (\`app_runtime_exports.c\`) | **${data.runtime_auto_exports.total}** | cJSON ${data.runtime_auto_exports.cjson.length} + libc/POSIX/math ${data.runtime_auto_exports.libc.length} + LVGL v9 ${data.runtime_auto_exports.lvgl.length} (core LVGL/cJSON symbols are exported directly by other platform \`.c\` modules) |`,
    `| Blocked private memory primitives (\`PRIVATE_MEMORY_IMPORTS\`) | **${data.private_blocked.length}** | Internal accounting settlement and trusted-context primitives rejected at build time and Stage B preflight |`,
    '',
    '## Public Platform Header Exports',
    ''
  ];

  const emittedHeaders = new Set();
  for (const group of HEADER_GROUPS) {
    const present = group.headers.filter((h) => data.headers[h]?.length);
    if (!present.length) continue;
    lines.push(`### ${group.titleEn || group.title}`, '');
    for (const rel of present) {
      emittedHeaders.add(rel);
      const syms = data.headers[rel];
      lines.push(`#### \`${includeHint(rel)}\` (${syms.length})`, '');
      lines.push(`Source: \`${rel}\``, '');
      lines.push(syms.map((s) => `\`${s}\``).join(' · '), '');
    }
  }

  const remaining = Object.keys(data.headers).filter((h) => !emittedHeaders.has(h)).sort();
  if (remaining.length) {
    lines.push('### Additional Public Headers', '');
    for (const rel of remaining) {
      const syms = data.headers[rel];
      lines.push(`#### \`${includeHint(rel)}\` (${syms.length})`, '');
      lines.push(`Source: \`${rel}\``, '');
      lines.push(syms.map((s) => `\`${s}\``).join(' · '), '');
    }
  }

  lines.push(
    '## Incremental Runtime Auto-Exports (`app_runtime_exports.c`)',
    '',
    `Maintained automatically by \`tools/gen_platform_exports.py\` to reuse linked main-firmware addresses with zero code bloat. **Note**: This table lists only the ${data.runtime_auto_exports.total} incremental auto-exports; frequently used core symbols (such as \`lv_label_create\`, \`lv_obj_set_pos\`, \`cJSON_Delete\`, and \`cJSON_GetObjectItemCaseSensitive\`) are already exported directly by core modules like \`src/ui/platform/epd_app.c\`. Always refer to \`epd-app-sdk/firmware/exports.json\` for the complete runtime export list.`,
    '',
    `### cJSON Incremental Exports (${data.runtime_auto_exports.cjson.length})`,
    '',
    data.runtime_auto_exports.cjson.map((s) => `\`${s}\``).join(' · '),
    '',
    `### libc / POSIX / Math Incremental Exports (${data.runtime_auto_exports.libc.length})`,
    '',
    data.runtime_auto_exports.libc.map((s) => `\`${s}\``).join(' · '),
    '',
    `### LVGL v9 Incremental Exports (${data.runtime_auto_exports.lvgl.length})`,
    '',
    '| Symbol Prefix | Count | Exported Symbols |',
    '| --- | ---: | --- |'
  );

  for (const [prefix, syms] of groupLvglByPrefix(data.runtime_auto_exports.lvgl)) {
    lines.push(`| \`${prefix}\` | ${syms.length} | ${syms.map((s) => `\`${s}\``).join(' ')} |`);
  }

  lines.push(
    '',
    `## Blocked Private Memory Symbols (${data.private_blocked.length})`,
    '',
    'The symbols below are internal platform accounting-settlement and trusted-context primitives. Dynamic apps are strictly prohibited from importing them (`check_app_imports.py`, `check_community_sap.py`, and on-device Stage B preflight all reject them with `missing_import`):',
    '',
    data.private_blocked.map((s) => `\`${s}\``).join(' · '),
    '',
    '## Related Documentation',
    '',
    '- [Platform API Overview & Export Rules](api-reference.md)',
    '- [SAP Package Format & Preflight](sap-format.md)',
    '- [Extending Platform APIs & Exports](../contributing/platform-development.md)',
    ''
  );

  return lines.join('\n');
}

export function syncSvgExportCounts(rtmTotal) {
  const countStr = rtmTotal.toLocaleString('en-US');
  const svgTargets = [
    [path.join(docsRoot, 'public/assets/system-architecture.svg'), /\b\d[\d,]*\s*固件导出符号/g, `${countStr} 固件导出符号`],
    [path.join(docsRoot, 'public/assets/system-architecture-en.svg'), /\b\d[\d,]*\s*Firmware Exports/g, `${countStr} Firmware Exports`]
  ];
  for (const [svgPath, pattern, replacement] of svgTargets) {
    if (!fs.existsSync(svgPath)) continue;
    const prev = fs.readFileSync(svgPath, 'utf8');
    const next = prev.replace(pattern, replacement);
    if (prev !== next) fs.writeFileSync(svgPath, next, 'utf8');
  }
}

export function syncApiIndex({ writeMarkdown = true } = {}) {
  const elfInfo = readMainElfRtmInfo();
  if (writeMarkdown && elfInfo && !elfInfo.hasInputTestExport) {
    const baselinePayload = {
      schema_version: 1,
      target: elfInfo.target,
      build_id: elfInfo.buildId,
      platform_commit: elfInfo.platformCommit,
      sdk_commit: elfInfo.sdkCommit,
      export_count: elfInfo.total,
      exports: elfInfo.symbols
    };
    const nextBaseline = JSON.stringify(baselinePayload, null, 2) + '\n';
    const prevBaseline = fs.existsSync(FIRMWARE_EXPORTS_BASELINE_PATH)
      ? fs.readFileSync(FIRMWARE_EXPORTS_BASELINE_PATH, 'utf8')
      : '';
    if (prevBaseline !== nextBaseline) {
      fs.mkdirSync(path.dirname(FIRMWARE_EXPORTS_BASELINE_PATH), { recursive: true });
      fs.writeFileSync(FIRMWARE_EXPORTS_BASELINE_PATH, nextBaseline, 'utf8');
    }
    const ciProfile = buildCiHcpuCompileProfile();
    if (ciProfile) {
      const nextCiProfile = JSON.stringify(ciProfile, null, 2) + '\n';
      const prevCiProfile = fs.existsSync(CI_HCPU_COMPILE_PROFILE_PATH)
        ? fs.readFileSync(CI_HCPU_COMPILE_PROFILE_PATH, 'utf8')
        : '';
      if (prevCiProfile !== nextCiProfile) {
        fs.mkdirSync(path.dirname(CI_HCPU_COMPILE_PROFILE_PATH), { recursive: true });
        fs.writeFileSync(CI_HCPU_COMPILE_PROFILE_PATH, nextCiProfile, 'utf8');
      }
    }
  }
  const data = buildApiData();
  if (writeMarkdown) {
    syncSvgExportCounts(data.firmware_rtm_total);
    const targets = [
      [path.join(docsRoot, 'content/reference/api-index.md'), renderApiIndexMarkdown(data, 'zh')],
      [path.join(docsRoot, 'content-en/reference/api-index.md'), renderApiIndexMarkdown(data, 'en')]
    ];
    for (const [outPath, next] of targets) {
      fs.mkdirSync(path.dirname(outPath), { recursive: true });
      const prev = fs.existsSync(outPath) ? fs.readFileSync(outPath, 'utf8') : '';
      if (prev !== next) fs.writeFileSync(outPath, next, 'utf8');
    }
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
