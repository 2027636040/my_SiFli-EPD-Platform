import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { docsRoot, repositoryRoot, listFiles, posix } from './catalog.mjs';
import { collectPublicHeaders, includeHint } from './gen-api-index.mjs';

export const FORBIDDEN_PATTERNS = [
  [/\b10\.\d{1,3}\.\d{1,3}\.\d{1,3}\b/, 'Internal intranet 10.x IP leaked'],
  [/\b172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3}\b/, 'Internal intranet 172.16-31.x IP leaked'],
  [/\b192\.168\.(?!169\.1\b)\d{1,3}\.\d{1,3}\b/, 'Non-AP private 192.168.x.x IP leaked (only documented SoftAP 192.168.169.1 is allowed)'],
  [/\/mnt\/[a-z]\/program\//i, 'Private developer workstation WSL path leaked'],
  [/[A-Za-z]:[\\/](?:Users|program)[\\/]/i, 'Private developer Windows workstation path leaked'],
  [/\/(?:Users|home)\/[A-Za-z0-9_.-]+\//, 'Private developer home directory path leaked'],
  [/\[REDACTED\]/i, 'Lazy redaction placeholder [REDACTED] leaked (use self-explanatory example value)'],
  [/Bloom UI/i, 'Internal codename Bloom UI leaked'],
  [/\bRoute\s+A[0-9]\b/i, 'Internal refactor route codename leaked'],
  [/仅供内部参考/, 'Internal-only watermark leaked'],
  [/platform\/epd_http\.h/, 'Fabricated header platform/epd_http.h'],
  [/\bSTORAGE_VOLUME_(?:SD|INTERNAL)\b/, 'Fabricated enum STORAGE_VOLUME_*'],
  [/\bSTORAGE_APP_AREA_DATA\b/, 'Fabricated enum STORAGE_APP_AREA_DATA'],
  [/\bepd_http_(?:request|session_destroy)\b/, 'Fabricated async HTTP API'],
  [/\bstorage_file_(?:read|write)\s*\(/, 'Fabricated storage_file_read/write API'],
  [/\.priority\s*=\s*(?:[0-9]|1[0-9])[uUlL]*\b/, 'Invalid background service priority < 20'],
  [/\b(?:epd_cold_state_open|epd_cold_state_checkpoint|rt_dlmodule_self)\b/, 'Fabricated runtime API'],
  [/\bEPD_SERVICE_UI_(?:SCALE|LOCALE)\b/, 'Fabricated event EPD_SERVICE_UI_SCALE/LOCALE (use EPD_SERVICE_UI_SETTINGS)'],
  [/\bEPD_MEDIA_AUDIO_MUSIC\b/, 'Fabricated macro EPD_MEDIA_AUDIO_MUSIC (use AUDIO_TYPE_LOCAL_MUSIC from <audio_server.h>)'],
  [/\bvoid\s+epd_app_release_tf\s*\(\s*void\s*\)/, 'Wrong epd_app_release_tf signature (use bool epd_app_release_tf(epd_service_t *, uint32_t))'],
  [/4\.625\s*MiB/, 'Outdated Flash LittleFS size 4.625 MiB (current ptab.json fs_root is 4.375 MiB)'],
  [/\b3552\s*KiB\b/, 'Outdated HCPU Flash partition size 3552 KiB (current ptab.json main:1 is 3712 KiB)'],
  [/\b(?:1,56[19]|1,57[02])\b/, 'Outdated firmware RTMSymTab export count (current baseline is in docs/data/firmware-exports-baseline.json)'],
  [/\b(?:RR_FORMAT_RGB565|RR_BLIT_RGB565|RR_SCALE_GRAY4_TO_RGB565|fill_rgb565)\b/, 'Removed RGB565 reader-render symbol'],
  [/\bEPD_APP_ABI_VERSION\b/, 'Fabricated macro EPD_APP_ABI_VERSION (use EPD_APP_ABI)'],
  [/\bepd_app_service_(?:register|request_ui_step)\b/, 'Fabricated service API'],
  [/\bforbidden_import\b/, 'Fabricated reason_code forbidden_import (use missing_import)'],
  [/\bepd_svg_render\b/, 'Uncompiled/unexported API epd_svg_render'],
  [/\bepd_json_delete\b/, 'Unexported API epd_json_delete'],
  [/\bepd_service_signal\b/, 'Fabricated service API epd_service_signal (use epd_service_wake)'],
  [/\bepd_checkpoint_(?:write|read)\b/, 'Fabricated checkpoint API epd_checkpoint_write/read (use epd_checkpoint_register + epd_checkpoint_changed)']
];

export const ALLOWED_CONTAINER_TYPES = new Set(['', 'info', 'tip', 'warning', 'danger', 'details', 'raw', 'code-group']);

const EXTERNAL_SDK_HEADERS = [
  'assert.h', 'ctype.h', 'dirent.h', 'errno.h', 'fcntl.h', 'float.h', 'inttypes.h',
  'limits.h', 'math.h', 'stdarg.h', 'stdbool.h', 'stddef.h', 'stdint.h', 'stdio.h',
  'stdlib.h', 'string.h', 'strings.h', 'sys/stat.h', 'sys/time.h', 'sys/types.h',
  'time.h', 'unistd.h',
  'rtthread.h', 'rthw.h', 'rtdevice.h', 'rtdbg.h', 'finsh.h',
  'dfs_posix.h', 'dfs_file.h', 'dfs_fs.h',
  'lvgl.h', 'cJSON.h', 'gui_app_fwk.h', 'audio_server.h'
];

const GENERATED_OR_EXAMPLE_LOCAL_HEADERS = [
  'epd_app_profile.h', 'rtconfig.h', 'cconfig.h',
  'lang_pack.h', 'epd_strings.h', 'module_name.h', 'app_id.h',
  'demo_state.h', 'managed_job.h', 'operation_example.h'
];

const C_PLATFORM_CALL_PREFIX = /^(?:epd_|storage_|app_service_|app_memory_|app_package_|frontlight_|network_|system_time_|reading_font_|ui_settings_|ui_ai_|ui_speech_|speech_input_|crf_|cri_|crr_|crd_)/;

export function stripPsStringsAndComments(line) {
  let out = '';
  let i = 0;
  let quote = null;
  while (i < line.length) {
    const ch = line[i];
    if (!quote) {
      if (ch === '#') break;
      if (ch === "'" || ch === '"') {
        quote = ch;
        out += ' ';
        i++;
        continue;
      }
      out += ch;
      i++;
    } else if (quote === "'") {
      if (ch === "'" && line[i + 1] === "'") {
        i += 2;
        continue;
      }
      if (ch === "'") quote = null;
      i++;
    } else {
      if (ch === '`' && i + 1 < line.length) {
        i += 2;
        continue;
      }
      if (ch === '"') quote = null;
      i++;
    }
  }
  return out;
}

export function extractFencedBlocks(body) {
  const blocks = [];
  const lines = body.split('\n');
  let open = null;
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    if (!open) {
      const m = line.match(/^([ \t]*)(`{3,})([^\n]*)$/);
      if (m) {
        const info = m[3].trim().toLowerCase();
        open = { indent: m[1], fence: m[2], info, lang: info.split(/\s+/)[0] || '', lines: [], startLine: i + 1 };
      }
    } else {
      const closeRe = new RegExp(`^[ \\t]*\`{${open.fence.length},}[ \\t]*$`);
      if (closeRe.test(line)) {
        blocks.push(open);
        open = null;
      } else {
        open.lines.push(open.indent && line.startsWith(open.indent) ? line.slice(open.indent.length) : line);
      }
    }
  }
  assert.equal(open, null, `Unclosed code fence detected (opened at line ${open?.startLine})`);
  return blocks;
}

function iterateNonFenceLines(body, fn) {
  const lines = body.split('\n');
  let openFence = null;
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    if (!openFence) {
      const m = line.match(/^[ \t]*(`{3,})/);
      if (m) {
        openFence = m[1];
        continue;
      }
      fn(line, i + 1);
    } else {
      const closeRe = new RegExp(`^[ \\t]*\`{${openFence.length},}[ \\t]*$`);
      if (closeRe.test(line)) openFence = null;
    }
  }
}

export function extractAndVerifyContainers(body, sourceLabel) {
  const containers = [];
  const stack = [];
  iterateNonFenceLines(body, (line, lineNo) => {
    const m = line.match(/^[ \t]*(:::+)[ \t]*([^\n]*)$/);
    if (!m) return;
    const rest = m[2].trim();
    if (!rest) {
      assert.ok(stack.length > 0, `${sourceLabel}:${lineNo}: unmatched closing ":::" container fence`);
      containers.push(stack.pop());
      return;
    }
    const type = rest.split(/\s+/)[0].toLowerCase();
    assert.ok(
      ALLOWED_CONTAINER_TYPES.has(type),
      `${sourceLabel}:${lineNo}: unsupported VitePress container "::: ${type}" (renders raw ":::" in HTML; use info, tip, warning, danger, or details)`
    );
    stack.push(type);
  });
  assert.equal(stack.length, 0, `${sourceLabel}: unclosed ":::" container (${stack.join(', ')})`);
  return containers;
}

export function extractMarkdownHeadings(body) {
  const headings = [];
  iterateNonFenceLines(body, (line) => {
    const m = line.match(/^(#{1,4})\s+(.+?)\s*$/);
    if (m) headings.push({ level: m[1].length, text: m[2] });
  });
  return headings;
}

export function extractMarkdownTables(body) {
  const tables = [];
  const nonFence = [];
  iterateNonFenceLines(body, (line) => nonFence.push(line));
  const countCells = (row) => {
    const trimmed = row.trim().replace(/^\|/, '').replace(/\|$/, '');
    return trimmed.split(/(?<!\\)\|/).length;
  };
  const isSep = (row) => {
    const trimmed = row.trim();
    if (!trimmed.includes('|') || !trimmed.includes('-')) return false;
    const cells = trimmed.replace(/^\|/, '').replace(/\|$/, '').split('|');
    return cells.length >= 1 && cells.every((c) => /^\s*:?-{3,}:?\s*$/.test(c));
  };
  let i = 0;
  while (i < nonFence.length) {
    if (nonFence[i].includes('|') && i + 1 < nonFence.length && isSep(nonFence[i + 1])) {
      const cols = countCells(nonFence[i]);
      let rows = 1; // header row
      i += 2;
      while (i < nonFence.length && nonFence[i].trim().startsWith('|')) {
        rows++;
        i++;
      }
      tables.push({ cols, rows });
    } else {
      i++;
    }
  }
  return tables;
}

export function buildCHeaderAllowlists() {
  const appAllowed = new Set([...EXTERNAL_SDK_HEADERS, ...GENERATED_OR_EXAMPLE_LOCAL_HEADERS]);
  for (const rel of collectPublicHeaders()) {
    appAllowed.add(includeHint(rel));
    appAllowed.add(path.basename(rel));
  }
  const commonRoot = path.join(repositoryRoot, 'modules/common');
  if (fs.existsSync(commonRoot)) {
    for (const f of listFiles(commonRoot)) {
      if (!f.endsWith('.h')) continue;
      const relCommon = posix(path.relative(commonRoot, f));
      appAllowed.add(relCommon);
      appAllowed.add(`common/${relCommon}`);
      appAllowed.add(`modules/common/${relCommon}`);
      appAllowed.add(path.basename(f));
    }
  }

  const repoAllowed = new Set([...appAllowed, 'ptab.h', 'custom_mem_map.h']);
  for (const tree of ['src', 'components', 'modules', 'boards']) {
    const treeRoot = path.join(repositoryRoot, tree);
    if (!fs.existsSync(treeRoot)) continue;
    for (const f of listFiles(treeRoot)) {
      if (!f.endsWith('.h')) continue;
      const repoRel = posix(path.relative(repositoryRoot, f));
      const treeRel = posix(path.relative(treeRoot, f));
      repoAllowed.add(repoRel);
      repoAllowed.add(treeRel);
      repoAllowed.add(path.basename(f));
      const incMarker = '/include/';
      const idx = repoRel.indexOf(incMarker);
      if (idx !== -1) {
        repoAllowed.add(repoRel.slice(idx + incMarker.length));
      }
    }
  }
  return { appAllowed, repoAllowed };
}

export function verifyCSnippetIncludes(snippet, sourceLabel, isInternalOrComponent, headerAllowlists) {
  const clean = snippet
    .replace(/\/\*[\s\S]*?\*\//g, ' ')
    .replace(/\/\/[^\n]*/g, ' ');
  const allow = isInternalOrComponent ? headerAllowlists.repoAllowed : headerAllowlists.appAllowed;
  for (const m of clean.matchAll(/^[ \t]*#[ \t]*include[ \t]*([<"])([^>"\n]+)[>"]/gm)) {
    const inc = m[2].trim().replace(/\\/g, '/').replace(/^\.\//, '');
    assert.ok(
      allow.has(inc),
      `${sourceLabel}: C code block includes unknown or unbundled header "${inc}" (${isInternalOrComponent ? 'not found in repository or SDK headers' : 'not exported in public app SDK'})`
    );
  }
}

function splitTopLevelCommas(text) {
  const trimmed = text.trim();
  if (!trimmed) return [];
  const parts = [];
  let depthParen = 0;
  let depthBracket = 0;
  let depthBrace = 0;
  let start = 0;
  for (let i = 0; i < trimmed.length; i++) {
    const ch = trimmed[i];
    if (ch === '(') depthParen++;
    else if (ch === ')' && depthParen > 0) depthParen--;
    else if (ch === '[') depthBracket++;
    else if (ch === ']' && depthBracket > 0) depthBracket--;
    else if (ch === '{') depthBrace++;
    else if (ch === '}' && depthBrace > 0) depthBrace--;
    else if (ch === ',' && depthParen === 0 && depthBracket === 0 && depthBrace === 0) {
      parts.push(trimmed.slice(start, i).trim());
      start = i + 1;
    }
  }
  parts.push(trimmed.slice(start).trim());
  return parts;
}

function recordArity(map, fnName, paramsRaw, headerRel) {
  const params = paramsRaw.trim();
  let min;
  let max;
  if (!params || params === 'void') {
    min = 0;
    max = 0;
  } else {
    const parts = splitTopLevelCommas(params);
    if (parts[parts.length - 1] === '...') {
      min = parts.length - 1;
      max = Infinity;
    } else {
      min = parts.length;
      max = parts.length;
    }
  }
  const prev = map.get(fnName);
  if (prev) {
    prev.min = Math.min(prev.min, min);
    prev.max = Math.max(prev.max, max);
  } else {
    map.set(fnName, { min, max, header: headerRel });
  }
}

function extractPrototypesFromHeader(rawText, headerRel, targetMap) {
  let text = rawText
    .replace(/\/\*[\s\S]*?\*\//g, ' ')
    .replace(/\/\/[^\n]*/g, ' ')
    .replace(/^[ \t]*#[ \t]*ifdef\s+__cplusplus[\s\S]*?^[ \t]*#[ \t]*endif\b[^\n]*/gm, ' ')
    .replace(/^[ \t]*#[ \t]*[^\n]*(?:\\\r?\n[^\n]*)*/gm, ' ');

  // Capture static inline function definitions before stripping brace blocks
  for (const m of text.matchAll(/\bstatic\s+inline\b[^{;]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(([^()]*?(?:\([^()]*\)[^()]*)*)\)\s*\{/g)) {
    recordArity(targetMap, m[1], m[2], headerRel);
  }

  let topLevel = '';
  let depth = 0;
  for (let i = 0; i < text.length; i++) {
    const ch = text[i];
    if (ch === '{') {
      depth++;
      topLevel += ' ';
    } else if (ch === '}') {
      if (depth > 0) depth--;
      topLevel += ' ';
    } else if (depth === 0) {
      topLevel += ch;
    }
  }

  for (const rawStmt of topLevel.split(';')) {
    const stmt = rawStmt.trim();
    if (!stmt || /\btypedef\b/.test(stmt)) continue;
    const m = stmt.match(/([A-Za-z_][A-Za-z0-9_*\s]+?)\b([A-Za-z_][A-Za-z0-9_]*)\s*\(([\s\S]*)\)$/);
    if (!m) continue;
    const prefix = m[1].trim();
    const fnName = m[2];
    const params = m[3];
    if (!prefix || /^(?:return|else)$/.test(prefix)) continue;
    recordArity(targetMap, fnName, params, headerRel);
  }
}

export function buildCSymbolAllowlists(data) {
  const appAllowed = new Set([
    ...Object.values(data.headers).flat(),
    ...data.runtime_auto_exports.cjson,
    ...data.runtime_auto_exports.libc,
    ...data.runtime_auto_exports.lvgl
  ]);
  const appArities = new Map();
  const commonHeaders = listFiles(path.join(repositoryRoot, 'modules/common'))
    .filter((f) => f.endsWith('.h'))
    .map((f) => posix(path.relative(repositoryRoot, f)));
  for (const rel of new Set([...collectPublicHeaders(), ...Object.keys(data.headers), ...commonHeaders])) {
    const full = path.join(repositoryRoot, rel);
    if (!fs.existsSync(full)) continue;
    const raw = fs.readFileSync(full, 'utf8');
    extractPrototypesFromHeader(raw, rel, appArities);
    const txt = raw.replace(/\/\*[\s\S]*?\*\//g, ' ').replace(/\/\/[^\n]*/g, ' ');
    for (const m of txt.matchAll(/#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) appAllowed.add(m[1]);
    for (const m of txt.matchAll(/\bstatic\s+inline\b[^{;]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) appAllowed.add(m[1]);
    if (rel.startsWith('modules/common/')) {
      for (const m of txt.matchAll(/\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) appAllowed.add(m[1]);
    }
  }
  const repoAllowed = new Set(appAllowed);
  const repoArities = new Map(
    [...appArities.entries()].map(([k, v]) => [k, { ...v }])
  );
  for (const tree of ['src', 'components', 'modules']) {
    for (const f of listFiles(path.join(repositoryRoot, tree))) {
      if (!/\.[ch]$/.test(f)) continue;
      const raw = fs.readFileSync(f, 'utf8');
      if (f.endsWith('.h')) {
        extractPrototypesFromHeader(raw, posix(path.relative(repositoryRoot, f)), repoArities);
      }
      const txt = raw.replace(/\/\*[\s\S]*?\*\//g, ' ').replace(/\/\/[^\n]*/g, ' ');
      for (const m of txt.matchAll(/\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) repoAllowed.add(m[1]);
      for (const m of txt.matchAll(/#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) repoAllowed.add(m[1]);
    }
  }
  return { appAllowed, repoAllowed, appArities, repoArities };
}

const C_CONTROL_KEYWORDS = new Set(['if', 'for', 'while', 'switch', 'return', 'sizeof', 'alignof', '_Static_assert']);

export function verifyCSnippetSymbols(snippet, sourceLabel, isInternalOrComponent, symbolAllowlists) {
  const clean = snippet
    .replace(/\/\*[\s\S]*?\*\//g, ' ')
    .replace(/\/\/[^\n]*/g, ' ')
    .replace(/"(?:\\.|[^"\\])*"/g, '""')
    .replace(/'(?:\\.|[^'\\])*'/g, "'x'");
  const localDefs = new Set(
    [...clean.matchAll(/\b(?:static\s+|extern\s+)?(?:const\s+)?[A-Za-z_][A-Za-z0-9_]*\s*\*?\s*([A-Za-z_][A-Za-z0-9_]*)\s*\([^;]*\)\s*\{/g)].map((m) => m[1])
  );
  const allow = isInternalOrComponent ? symbolAllowlists.repoAllowed : symbolAllowlists.appAllowed;
  const arities = isInternalOrComponent ? symbolAllowlists.repoArities : symbolAllowlists.appArities;

  for (const m of clean.matchAll(/\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) {
    const fn = m[1];
    if (C_CONTROL_KEYWORDS.has(fn) || localDefs.has(fn)) continue;
    // Skip macro definition headers: #define foo(...)
    const lineStart = clean.lastIndexOf('\n', m.index) + 1;
    const beforeOnLine = clean.slice(lineStart, m.index);
    if (/^[ \t]*#[ \t]*define\b/.test(beforeOnLine)) continue;

    if (C_PLATFORM_CALL_PREFIX.test(fn)) {
      assert.ok(
        allow.has(fn),
        `${sourceLabel}: C code block calls unknown or unexported API "${fn}()" (${isInternalOrComponent ? 'not found in repository sources' : 'not exported in public app SDK headers'})`
      );
    }

    if (arities && arities.has(fn)) {
      const openIdx = m.index + m[0].length - 1;
      let depth = 1;
      let closeIdx = -1;
      for (let i = openIdx + 1; i < clean.length; i++) {
        if (clean[i] === '(') depth++;
        else if (clean[i] === ')') {
          depth--;
          if (depth === 0) {
            closeIdx = i;
            break;
          }
        }
      }
      if (closeIdx === -1) continue;
      const inner = clean.slice(openIdx + 1, closeIdx).trim();
      const afterParen = clean.slice(closeIdx + 1).trimStart();
      const prevTokenMatch = beforeOnLine.trimEnd().match(/([A-Za-z0-9_*]+)$/);
      const prevTok = prevTokenMatch ? prevTokenMatch[1] : '';
      const looksLikeDecl = afterParen.startsWith(';') && Boolean(prevTok) && !/^(?:return|else|case)$/.test(prevTok);
      if (looksLikeDecl && inner.endsWith('...')) continue;
      const argCount = (!inner || (looksLikeDecl && inner === 'void')) ? 0 : splitTopLevelCommas(inner).length;
      const spec = arities.get(fn);
      const expectedDesc = spec.min === spec.max
        ? `${spec.min}`
        : (spec.max === Infinity ? `at least ${spec.min}` : `${spec.min}-${spec.max}`);
      assert.ok(
        argCount >= spec.min && argCount <= spec.max,
        `${sourceLabel}: C call/signature "${fn}(...)" has ${argCount} argument(s), expected ${expectedDesc} per ${spec.header}`
      );
    }
  }
}

export function collectSupplementalFiles() {
  const extra = [
    'README.md',
    'docs/index.md',
    'docs/en/index.md',
    'docs/.vitepress/theme/DocumentationHome.vue',
    'docs/public/assets/system-architecture.svg',
    'docs/public/assets/system-architecture-en.svg',
    'docs/data/catalog.json',
    'docs/data/examples.json',
    'docs/data/ci-hcpu-compile-profile.json',
    ...listFiles(path.join(docsRoot, 'examples'))
      .filter((f) => f.endsWith('.md'))
      .map((f) => posix(path.relative(repositoryRoot, f))),
    ...listFiles(path.join(repositoryRoot, 'modules'))
      .filter((f) => f.endsWith('.md'))
      .map((f) => posix(path.relative(repositoryRoot, f)))
  ];
  return [...new Set(extra)];
}
