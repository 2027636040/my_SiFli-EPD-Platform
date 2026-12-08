import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { parse, stringify } from 'yaml';
import { docsRoot, repositoryRoot, generatedRoot, repository, loadCatalog, listFiles, location, sourceMap, resolveLink } from './catalog.mjs';
import { syncApiIndex, extractAppSchema } from './gen-api-index.mjs';

const frontmatter = (data, body) => `---\n${stringify(data)}---\n\n${body.trim()}\n`;

export function parseDocument(raw) {
  const match = raw.match(/^---\r?\n([\s\S]*?)\r?\n---(?:\r?\n|$)/);
  if (!match) return { meta: {}, body: raw };
  let meta = {};
  try {
    meta = parse(match[1]) || {};
  } catch {
    meta = {};
  }
  return { meta, body: raw.slice(match[0].length) };
}

export const stripFrontmatter = (body) => parseDocument(body).body;

function replaceLeadingH1(body, title) {
  const lines = body.replace(/\r\n/g, '\n').split('\n');
  let inFence = false;
  for (let i = 0; i < lines.length; i++) {
    if (/^```/.test(lines[i])) inFence = !inFence;
    if (!inFence && /^#\s+/.test(lines[i])) {
      lines[i] = `# ${title}`;
      return lines.join('\n');
    }
  }
  return `# ${title}\n\n${body}`;
}

function buildExamplesPage(examples, locale = 'zh') {
  const isEn = locale === 'en';
  const sdkTemplates = examples.templates.filter((item) => item.sdkTemplate);
  const referenceSnippets = examples.templates.filter((item) => !item.sdkTemplate);

  const lines = isEn
    ? [
        '# Examples & Templates',
        '',
        'The platform provides three categories of reference source code: **minimal starter templates** for the standalone `epd-app-sdk` and `epd_dev.py init`, **complete official dynamic apps** under `modules/`, and **core runtime mechanism references**.',
        '',
        '## 1. Standalone SDK Templates (Ready for `epd_dev.py init`)',
        '',
        '```powershell',
        'python tools/epd_dev.py init myapp --template managed --dir "C:/work/myapp"',
        'python tools/epd_dev.py build --dir "C:/work/myapp" --compile-commands',
        'python tools/epd_dev.py push "C:/work/myapp/output/myapp.sap" --host 192.168.169.1 --volume sd --user admin',
        '```',
        '',
        '| Template | `--template` | Description | Source Directory |',
        '| --- | --- | --- | --- |'
      ]
    : [
        '# 示例与模板',
        '',
        '平台提供三类参考源码：面向独立 `epd-app-sdk` 与 `epd_dev.py init` 的**最小入门模板**、仓库 `modules/` 下的**完整官方动态应用**，以及**核心机制代码参考**。',
        '',
        '## 一、独立开发模板（`epd_dev.py init` 可直接使用）',
        '',
        '```powershell',
        'python tools/epd_dev.py init myapp --template managed --dir "C:/work/myapp"',
        'python tools/epd_dev.py build --dir "C:/work/myapp" --compile-commands',
        'python tools/epd_dev.py push "C:/work/myapp/output/myapp.sap" --host 192.168.169.1 --volume sd --user admin',
        '```',
        '',
        '| 模板名称 | `--template` | 说明 | 源码目录 |',
        '| --- | --- | --- | --- |'
      ];

  for (const item of sdkTemplates) {
    if (!fs.existsSync(path.join(repositoryRoot, item.source))) {
      throw new Error(`Missing template source: ${item.source}`);
    }
    const flag = item.template ? `\`${item.template}\`` : (isEn ? 'Code reference' : '代码参考');
    const title = isEn ? (item.titleEn || item.title) : item.title;
    const desc = isEn ? (item.descriptionEn || item.description) : item.description;
    lines.push(`| ${title} | ${flag} | ${desc} | [${item.id}](${repository}/tree/main/${item.source}) |`);
  }

  lines.push(
    '',
    isEn ? '## 2. Complete Official Dynamic Applications' : '## 二、完整官方动态应用源码',
    '',
    isEn ? '| Application | App ID | Core Capabilities | Source Directory |' : '| 应用 | 应用 ID | 核心能力 | 源码目录 |',
    '| --- | --- | --- | --- |'
  );
  for (const app of examples.apps) {
    if (!fs.existsSync(path.join(repositoryRoot, app.source))) {
      throw new Error(`Missing example app source: ${app.source}`);
    }
    const title = isEn ? (app.titleEn || app.title) : app.title;
    const desc = isEn ? (app.descriptionEn || app.description) : app.description;
    lines.push(`| ${title} | \`${app.id}\` | ${desc} | [${app.source}](${repository}/tree/main/${app.source}) |`);
  }

  if (referenceSnippets.length) {
    lines.push(
      '',
      isEn ? '## 3. Core Runtime & Resident Firmware Reference Snippets' : '## 三、核心机制与常驻固件代码参考',
      '',
      isEn
        ? 'The sources below demonstrate low-level platform mechanisms (and are compiled directly by host regression suites). They **cannot be built directly as standalone `.sap` templates**; dynamic apps must persist state via `epd_checkpoint_*` (see the `managed` template above).'
        : '以下源码用于演示平台底层运行机制（并由主机回归套件直接编译验证），**不可直接作为独立 `.sap` 模板编译**；动态应用持久化请使用 `epd_checkpoint_*`（见上方 `managed` 模板）。',
      '',
      isEn ? '| Reference | Description | Source Directory |' : '| 参考名称 | 说明 | 源码目录 |',
      '| --- | --- | --- |'
    );
    for (const item of referenceSnippets) {
      if (!fs.existsSync(path.join(repositoryRoot, item.source))) {
        throw new Error(`Missing reference source: ${item.source}`);
      }
      const title = isEn ? (item.titleEn || item.title) : item.title;
      const desc = isEn ? (item.descriptionEn || item.description) : item.description;
      lines.push(`| ${title} | ${desc} | [${item.id}](${repository}/tree/main/${item.source}) |`);
    }
  }
  return lines.join('\n');
}

function buildLlmsTxt(catalog, site, apiData, locale = 'zh') {
  const isEn = locale === 'en';
  const lines = isEn
    ? [
        '# SiFli-EPD-Platform Developer Documentation',
        '',
        '> Developer documentation for SiFli-EPD-Platform (SF32LB57 E-Ink dynamic application platform based on SiFli SDK, RT-Thread, and LVGL 9; ABI v2, SAP format v1).',
        '',
        '## Machine-Readable Artifacts',
        '',
        `- [API Export & Header Index JSON](${site.url}api-index.json): ${apiData.indexed_in_platform_headers} platform header symbols, ${apiData.runtime_auto_exports.total} runtime exports, ${apiData.private_blocked.length} blocked private symbols.`,
        `- [Application Manifest JSON Schema](${site.url}schema/app.schema.json): JSON Schema (Draft 2020-12) for \`app.json\`.`,
        `- [Full Consolidated Documentation](${site.url}en/llms-full.txt): Single-file Markdown digest of core guides, references, and error codes.`,
        `- [Chinese LLM Index (简体中文)](${site.url}llms.txt): Alternate language index.`,
        '',
        '## Core Hard Rules for Dynamic Apps',
        '',
        '- App `id` must match `^[a-z0-9_]{1,7}$`, not in reserved IDs (`all`, `none`, `Main`, `settings`, `files`, `portal`).',
        '- Manifest requires `"abi": 2`, `"name"` (1-47 UTF-8 bytes), positive uint32 `"version"` and `"data_version"`; `"target"` and `"build_id"` are auto-injected at package time. Optional capabilities include `settings`, `background`, `lockscreen`, `sleep_cover`, `widgets` (max 2), `file_extensions`, and `file_volume`.',
        '- Export `app_main` and `epd_app_info` in `exports.map` (plus `epd_app_background` when `"background": true`, `module_init`/`module_cleanup` when using `i18n/`, and `epd_app_release_tf` if opting into Flash retention during TF USB export).',
        '- Background service `priority` must be in `[20, RT_THREAD_PRIORITY_MAX - 1]` and `stack_size` in `[2048, 32768]`.',
        '- Allocate large buffers via `epd_app_alloc(..., EPD_APP_PSRAM)`, persist cold checkpoints via `epd_checkpoint_*` (never resident-only `epd_cold_state_*`), and never import `private_blocked` memory settlement symbols.',
        '- Internal Flash LittleFS total capacity is `4.375 MiB` (`0x00460000`); put media/large assets on `/sdcard`.',
        '- Use `python tools/epd_dev.py init|check|build|push|device-info|logs|diag` with portable `epd-app-sdk` or in-repo checkout.',
        ''
      ]
    : [
        '# SiFli-EPD-Platform 开发者文档索引',
        '',
        '> SiFli-EPD-Platform 墨水屏动态应用与固件平台开发者文档（基于 SF32LB57、SiFli SDK、RT-Thread 与 LVGL 9；应用 ABI v2，SAP 包格式 v1）。',
        '',
        '## 机器可读资源',
        '',
        `- [公开头文件与导出符号 JSON](${site.url}api-index.json)：收录 ${apiData.indexed_in_platform_headers} 个公开头文件符号、${apiData.runtime_auto_exports.total} 个运行库增量导出与 ${apiData.private_blocked.length} 个禁止导入的私有符号。`,
        `- [应用清单 JSON Schema](${site.url}schema/app.schema.json)：\`app.json\` 的 Draft 2020-12 校验模式。`,
        `- [完整合并开发者文档](${site.url}llms-full.txt)：汇总核心开发指南、API 参考与错误码的单文件 Markdown。`,
        `- [English LLM Index](${site.url}en/llms.txt)：英文版文档索引。`,
        '',
        '## 动态应用七条硬性规则',
        '',
        '- 应用 `id` 必须匹配 `^[a-z0-9_]{1,7}$`，禁止使用保留 ID（`all`、`none`、`Main`、`settings`、`files`、`portal`）。',
        '- `app.json` 必填 `"abi": 2`、`"name"`（1–47 UTF-8 字节）、正整数 `"version"` 与 `"data_version"`；`"target"` 与 `"build_id"` 由打包器自动注入。可选能力包含 `settings`、`background`、`lockscreen`、`sleep_cover`、`widgets`（最多 2 项）、`file_extensions` 与 `file_volume`。',
        '- `exports.map` 必须导出 `app_main` 与 `epd_app_info`（`"background": true` 时另加 `epd_app_background`，使用 `i18n/` 时另加 `module_init`/`module_cleanup`，需在 TF 卡 USB 导出时保留 Flash 运行时另加 `epd_app_release_tf`）。',
        '- 后台服务线程 `priority` 须在 `[20, RT_THREAD_PRIORITY_MAX - 1]`，`stack_size` 须在 `[2048, 32768]`。',
        '- 大块缓冲统一调用 `epd_app_alloc(..., EPD_APP_PSRAM)`，冷状态持久化统一使用 `epd_checkpoint_*`（严禁调用常驻专属 `epd_cold_state_*` 或导入 `private_blocked` 私有内存结算原语）。',
        '- 内部 Flash LittleFS 总容量为 `4.375 MiB`（`0x00460000`），大体积媒体与资源请存放于 `/sdcard`。',
        '- 使用 `python tools/epd_dev.py init|check|build|push|device-info|logs|diag` 搭配独立 `epd-app-sdk` 或平台源码仓完成开发闭环。',
        ''
      ];

  for (const section of catalog.sections) {
    const secTitle = isEn ? (section.titleEn || section.title) : section.title;
    const secDesc = isEn ? (section.descriptionEn || section.description) : section.description;
    lines.push(`## ${secTitle}`, '');
    if (secDesc) lines.push(secDesc, '');
    for (const groupId of section.groups) {
      const articles = catalog.articles.filter((entry) => entry.group === groupId);
      for (const article of articles) {
        const title = isEn ? article.titleEn : article.title;
        const rawDesc = isEn ? article.descriptionEn : article.description;
        const desc = rawDesc ? `: ${rawDesc}` : '';
        const route = isEn ? article.urlEn : article.url;
        lines.push(`- [${title}](${site.url}${route.slice(1)})${desc}`);
      }
    }
    if (section.id === 'guides') {
      if (isEn) {
        lines.push(`- [Examples & Templates](${site.url}en/guides/examples/): Standalone SDK starter templates and official dynamic app source index.`);
      } else {
        lines.push(`- [示例与模板](${site.url}guides/examples/): 独立 SDK 模板与官方动态应用源码索引。`);
      }
    }
    lines.push('');
  }
  return lines.join('\n');
}

function scanInlineMarkdownLinks(line, onLink) {
  let out = '';
  let i = 0;
  while (i < line.length) {
    const ch = line[i];
    if (ch === '\\' && i + 1 < line.length) {
      out += line.slice(i, i + 2);
      i += 2;
      continue;
    }
    if (ch === '`') {
      let ticks = 1;
      while (i + ticks < line.length && line[i + ticks] === '`') ticks++;
      const delim = '`'.repeat(ticks);
      const close = line.indexOf(delim, i + ticks);
      if (close !== -1) {
        out += line.slice(i, close + ticks);
        i = close + ticks;
        continue;
      }
      out += delim;
      i += ticks;
      continue;
    }
    const isImage = ch === '!' && line[i + 1] === '[';
    if (ch === '[' || isImage) {
      const labelStart = isImage ? i + 2 : i + 1;
      let j = labelStart;
      let depth = 1;
      while (j < line.length && depth > 0) {
        if (line[j] === '\\' && j + 1 < line.length) {
          j += 2;
          continue;
        }
        if (line[j] === '`') {
          let ticks = 1;
          while (j + ticks < line.length && line[j + ticks] === '`') ticks++;
          const close = line.indexOf('`'.repeat(ticks), j + ticks);
          j = close !== -1 ? close + ticks : j + ticks;
          continue;
        }
        if (line[j] === '[') depth++;
        else if (line[j] === ']') depth--;
        j++;
      }
      if (depth === 0 && line[j] === '(') {
        const label = line.slice(labelStart, j - 1);
        let k = j + 1;
        let parenDepth = 1;
        while (k < line.length && parenDepth > 0) {
          if (line[k] === '\\' && k + 1 < line.length) {
            k += 2;
            continue;
          }
          if (line[k] === '(') parenDepth++;
          else if (line[k] === ')') parenDepth--;
          k++;
        }
        if (parenDepth === 0) {
          const rawDest = line.slice(j + 1, k - 1).trim();
          const splitMatch = rawDest.match(/^(\S+)(\s+[\s\S]+)?$/);
          if (splitMatch) {
            const href = splitMatch[1].replace(/^<|>$/g, '');
            const titleSuffix = splitMatch[2] || '';
            const nextHref = onLink({ href, label, isImage });
            out += `${isImage ? '![' : '['}${label}](${nextHref}${titleSuffix})`;
            i = k;
            continue;
          }
        }
      }
    }
    out += ch;
    i++;
  }
  return out;
}

export function extractMarkdownLinks(markdown) {
  const links = [];
  const lines = markdown.replace(/\r\n/g, '\n').split('\n');
  let openFence = null;
  for (let idx = 0; idx < lines.length; idx++) {
    const line = lines[idx];
    if (!openFence) {
      const m = line.match(/^[ \t]*(`{3,}|~{3,})/);
      if (m) {
        openFence = m[1];
        continue;
      }
      scanInlineMarkdownLinks(line, ({ href, label, isImage }) => {
        links.push({ href, label, isImage, line: idx + 1 });
        return href;
      });
    } else {
      const ch = openFence[0];
      const closeRe = new RegExp(`^[ \\t]*\\${ch}{${openFence.length},}[ \\t]*$`);
      if (closeRe.test(line)) openFence = null;
    }
  }
  return links;
}

export function rewriteMarkdownLinks(markdown, articleSource, articleUrl, sources, site, options = {}) {
  const lines = markdown.replace(/\r\n/g, '\n').split('\n');
  let openFence = null;
  return lines.map((line) => {
    if (!openFence) {
      const m = line.match(/^[ \t]*(`{3,}|~{3,})/);
      if (m) {
        openFence = m[1];
        return line;
      }
      return scanInlineMarkdownLinks(line, ({ href }) => {
        if (href.startsWith('#')) {
          return `${site.url}${articleUrl.slice(1)}${href}`;
        }
        const resolved = resolveLink(href, articleSource, sources, options);
        if (resolved.startsWith('/')) {
          return resolved.startsWith(site.base)
            ? site.origin + resolved
            : site.url + resolved.slice(1);
        }
        return resolved;
      });
    }
    const ch = openFence[0];
    const closeRe = new RegExp(`^[ \\t]*\\${ch}{${openFence.length},}[ \\t]*$`);
    if (closeRe.test(line)) openFence = null;
    return line;
  }).join('\n');
}

function buildLlmsFullTxt(catalog, site, locale = 'zh') {
  const isEn = locale === 'en';
  const prioritySections = new Set(['getting-started', 'guides', 'reference', 'troubleshooting']);
  const sources = sourceMap(catalog, locale);
  const parts = [
    isEn
      ? '# SiFli-EPD-Platform Consolidated Developer Documentation (English)'
      : '# SiFli-EPD-Platform 开发者文档全量合集（中文）',
    '',
    isEn ? `Source: ${site.url}en/` : `来源：${site.url}`,
    ''
  ];
  for (const article of catalog.articles) {
    if (!prioritySections.has(article.section)) continue;
    const srcRel = isEn ? article.sourceEn : article.source;
    const routeUrl = isEn ? article.urlEn : article.url;
    const raw = fs.readFileSync(path.join(repositoryRoot, srcRel), 'utf8');
    const { body } = parseDocument(raw);
    const rewritten = rewriteMarkdownLinks(body.trim(), srcRel, routeUrl, sources, site, {
      locale,
      fallbackSource: article.componentSource
    });
    const headerComment = isEn
      ? `<!-- Source: ${srcRel} | URL: ${site.url}${routeUrl.slice(1)} -->`
      : `<!-- 来源：${srcRel} | 地址：${site.url}${routeUrl.slice(1)} -->`;
    parts.push(`---`, '', headerComment, '', rewritten, '');
  }
  return parts.join('\n');
}

export function prepare() {
  const isCi = Boolean(process.env.CI && process.env.CI !== '0' && process.env.CI !== 'false');
  const apiData = syncApiIndex({ writeMarkdown: !isCi });
  const catalog = loadCatalog({ requireEn: true });
  if (path.dirname(generatedRoot) !== docsRoot || path.basename(generatedRoot) !== '.generated') {
    throw new Error('Invalid generated directory');
  }
  fs.rmSync(generatedRoot, { recursive: true, force: true });
  fs.rmSync(path.join(docsRoot, '.vitepress/.temp'), { recursive: true, force: true });
  fs.mkdirSync(generatedRoot, { recursive: true });

  const outputs = new Set();
  const writePage = (url, body) => {
    const target = path.join(generatedRoot, url, 'index.md');
    if (outputs.has(target)) throw new Error(`Output collision: ${url}`);
    outputs.add(target);
    fs.mkdirSync(path.dirname(target), { recursive: true });
    fs.writeFileSync(target, body, 'utf8');
  };

  for (const locale of ['zh', 'en']) {
    const isEn = locale === 'en';
    const prefix = isEn ? '/en' : '';

    for (const article of catalog.articles) {
      const siblings = catalog.articles.filter((entry) => entry.section === article.section);
      const position = siblings.indexOf(article);
      const neighbor = (entry) => (entry ? { text: isEn ? entry.titleEn : entry.title, link: isEn ? entry.urlEn : entry.url } : false);
      const srcRel = isEn ? article.sourceEn : article.source;
      const pageTitle = isEn ? article.titleEn : article.title;
      const raw = fs.readFileSync(path.join(repositoryRoot, srcRel), 'utf8');
      const { meta, body: original } = parseDocument(raw);
      const body = replaceLeadingH1(original, pageTitle);
      const baseDesc = isEn ? article.descriptionEn : article.description;
      const description = baseDesc || (typeof meta.description === 'string' ? meta.description : '');
      const fm = {
        title: pageTitle,
        ...(description ? { description } : {}),
        sourcePath: srcRel,
        section: article.section,
        group: article.group,
        groupTitle: isEn ? article.groupTitleEn : article.groupTitle,
        prev: neighbor(siblings[position - 1]),
        next: neighbor(siblings[position + 1])
      };
      writePage(isEn ? article.urlEn : article.url, frontmatter(fm, body));
    }

    const groupTable = (group) => {
      const rows = catalog.articles
        .filter((entry) => entry.group === group.id)
        .map((entry) => {
          const title = isEn ? entry.titleEn : entry.title;
          const desc = isEn ? (entry.descriptionEn || '') : (entry.description || '');
          const link = isEn ? entry.urlEn : entry.url;
          return `| [${title}](${link}) | ${desc} |`;
        });
      return [isEn ? '| Document | Summary |' : '| 文档 | 摘要 |', '| --- | --- |', ...rows].join('\n');
    };

    for (const section of catalog.sections) {
      const secTitle = isEn ? (section.titleEn || section.title) : section.title;
      const secDesc = isEn ? (section.descriptionEn || section.description) : section.description;
      const groups = section.groups.map((id) => catalog.groups.find((group) => group.id === id));
      const parts = [`# ${secTitle}`];
      if (secDesc) parts.push(secDesc);
      for (const group of groups) {
        const grpTitle = isEn ? (group.titleEn || group.title) : group.title;
        const grpDesc = isEn ? (group.descriptionEn || group.description) : group.description;
        if (groups.length > 1) {
          parts.push(`## ${grpTitle}`);
          if (grpDesc) parts.push(grpDesc);
        }
        parts.push(groupTable(group));
        if (groups.length > 1) {
          const groupUrl = `${prefix}/${section.id}/${group.id}/`;
          if (!outputs.has(path.join(generatedRoot, groupUrl, 'index.md'))) {
            const groupBody = [`# ${grpTitle}`, ...(grpDesc ? [grpDesc] : []), groupTable(group)].join('\n\n');
            writePage(groupUrl, frontmatter({
              title: grpTitle,
              ...(grpDesc ? { description: grpDesc } : {}),
              section: section.id,
              prev: false,
              next: false
            }, groupBody));
          }
        }
      }
      if (section.id === 'guides') {
        if (isEn) {
          parts.push('## Examples & Templates', 'Browse standalone SDK starter templates and official dynamic app sources: [Examples & Templates](/en/guides/examples/).');
          writePage('/en/guides/examples/', frontmatter({
            title: 'Examples & Templates',
            description: 'Starter templates for standalone epd-app-sdk and complete in-repository official dynamic application sources.',
            section: 'guides',
            group: 'examples',
            groupTitle: 'Examples & Templates',
            prev: false,
            next: false
          }, buildExamplesPage(catalog.examples, 'en')));
        } else {
          parts.push('## 示例与模板', '查看独立开发模板与官方动态应用源码索引：[示例与模板](/guides/examples/)。');
          writePage('/guides/examples/', frontmatter({
            title: '示例与模板',
            description: '面向独立 epd-app-sdk 的入门模板与仓库内完整动态应用源码索引。',
            section: 'guides',
            group: 'examples',
            groupTitle: '示例与模板',
            prev: false,
            next: false
          }, buildExamplesPage(catalog.examples, 'zh')));
        }
      }
      writePage(`${prefix}/${section.id}/`, frontmatter({
        title: secTitle,
        ...(secDesc ? { description: secDesc } : {}),
        section: section.id,
        prev: false,
        next: false
      }, parts.join('\n\n')));
    }
  }

  const statsPayload = {
    firmwareExports: apiData.firmware_rtm_total.toLocaleString('en-US'),
    publicHeaders: Object.keys(apiData.headers).length
  };

  for (const [srcIndex, destIndex] of [
    [path.join(docsRoot, 'index.md'), path.join(generatedRoot, 'index.md')],
    [path.join(docsRoot, 'en/index.md'), path.join(generatedRoot, 'en/index.md')]
  ]) {
    const rawIndex = fs.readFileSync(srcIndex, 'utf8');
    const parsedIndex = parseDocument(rawIndex);
    fs.mkdirSync(path.dirname(destIndex), { recursive: true });
    fs.writeFileSync(destIndex, frontmatter({ ...parsedIndex.meta, stats: statsPayload }, parsedIndex.body), 'utf8');
  }

  const publicRoot = path.join(generatedRoot, 'public');
  fs.cpSync(path.join(docsRoot, 'public'), publicRoot, { recursive: true });

  for (const component of catalog.components) {
    const from = path.join(repositoryRoot, path.dirname(component.source), 'assets');
    if (!listFiles(from).length) continue;
    const article = catalog.articles.find((entry) => entry.source === component.source);
    fs.cpSync(from, path.join(publicRoot, article.url, 'assets'), { recursive: true });
    fs.cpSync(from, path.join(publicRoot, article.urlEn, 'assets'), { recursive: true });
  }

  const target = location(process.env.DOCS_SITE_URL);
  fs.mkdirSync(path.join(publicRoot, 'schema'), { recursive: true });
  fs.mkdirSync(path.join(publicRoot, 'en'), { recursive: true });
  fs.writeFileSync(path.join(publicRoot, 'api-index.json'), JSON.stringify(apiData, null, 2) + '\n', 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'schema/app.schema.json'), JSON.stringify(extractAppSchema(), null, 2) + '\n', 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'llms.txt'), buildLlmsTxt(catalog, target, apiData, 'zh'), 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'llms-full.txt'), buildLlmsFullTxt(catalog, target, 'zh'), 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'en/llms.txt'), buildLlmsTxt(catalog, target, apiData, 'en'), 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'en/llms-full.txt'), buildLlmsFullTxt(catalog, target, 'en'), 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'build-manifest.json'), JSON.stringify({
    base: target.base,
    locales: ['zh', 'en'],
    articles: catalog.articles,
    pages: outputs.size + 3,
    components: catalog.components.map((entry) => entry.source)
  }, null, 2) + '\n', 'utf8');

  console.log(`Prepared ${catalog.articles.length} bilingual articles (zh + en = ${catalog.articles.length * 2}), llms.txt (zh/en), api-index.json, and app.schema.json.`);
  return catalog;
}

if (process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href) prepare();
