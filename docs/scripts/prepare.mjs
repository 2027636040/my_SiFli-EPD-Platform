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

function buildExamplesPage(examples) {
  const sdkTemplates = examples.templates.filter((item) => item.sdkTemplate);
  const referenceSnippets = examples.templates.filter((item) => !item.sdkTemplate);
  const lines = [
    '# 示例与模板',
    '',
    '平台提供三类参考源码：面向独立 `epd-app-sdk` 与 `epd_dev.py init` 的**最小入门模板**、仓库 `modules/` 下的**完整官方动态应用**，以及**核心机制代码参考**。',
    '',
    '## 一、独立开发模板（`epd_dev.py init` 可直接使用）',
    '',
    '```powershell',
    'python tools/epd_dev.py init myapp --template hello --dir "C:/work/myapp"',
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
    const flag = item.template ? `\`${item.template}\`` : '代码参考';
    lines.push(`| ${item.title} | ${flag} | ${item.description} | [${item.id}](${repository}/tree/main/${item.source}) |`);
  }
  lines.push(
    '',
    '## 二、完整官方动态应用源码',
    '',
    '| 应用 | 应用 ID | 核心能力 | 源码目录 |',
    '| --- | --- | --- | --- |'
  );
  for (const app of examples.apps) {
    if (!fs.existsSync(path.join(repositoryRoot, app.source))) {
      throw new Error(`Missing example app source: ${app.source}`);
    }
    lines.push(`| ${app.title} | \`${app.id}\` | ${app.description} | [${app.source}](${repository}/tree/main/${app.source}) |`);
  }
  if (referenceSnippets.length) {
    lines.push(
      '',
      '## 三、核心机制与常驻固件代码参考',
      '',
      '以下源码用于演示平台底层运行机制（并由主机回归套件直接编译验证），**不可直接作为独立 `.sap` 模板编译**；动态应用持久化请使用 `epd_checkpoint_*`（见上方 `managed` 模板）。',
      '',
      '| 参考名称 | 说明 | 源码目录 |',
      '| --- | --- | --- |'
    );
    for (const item of referenceSnippets) {
      if (!fs.existsSync(path.join(repositoryRoot, item.source))) {
        throw new Error(`Missing reference source: ${item.source}`);
      }
      lines.push(`| ${item.title} | ${item.description} | [${item.id}](${repository}/tree/main/${item.source}) |`);
    }
  }
  return lines.join('\n');
}

function buildLlmsTxt(catalog, site, apiData) {
  const lines = [
    '# SiFli-EPD-Platform Developer Documentation',
    '',
    '> Developer documentation for SiFli-EPD-Platform (SF32LB57 E-Ink dynamic application platform based on SiFli SDK, RT-Thread, and LVGL 9; ABI v2, SAP format v1).',
    '',
    '## Machine-Readable Artifacts',
    '',
    `- [API Export & Header Index JSON](${site.url}api-index.json): ${apiData.indexed_in_platform_headers} platform header symbols, ${apiData.runtime_auto_exports.total} runtime exports, ${apiData.private_blocked.length} blocked private symbols.`,
    `- [Application Manifest JSON Schema](${site.url}schema/app.schema.json): JSON Schema (Draft 2020-12) for \`app.json\`.`,
    `- [Full Consolidated Documentation](${site.url}llms-full.txt): Single-file Markdown digest of core guides, references, and error codes.`,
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
  ];

  for (const section of catalog.sections) {
    lines.push(`## ${section.title}`, '');
    if (section.description) lines.push(section.description, '');
    for (const groupId of section.groups) {
      const articles = catalog.articles.filter((entry) => entry.group === groupId);
      for (const article of articles) {
        const desc = article.description ? `: ${article.description}` : '';
        lines.push(`- [${article.title}](${site.url}${article.url.slice(1)})${desc}`);
      }
    }
    if (section.id === 'guides') {
      lines.push(`- [示例与模板](${site.url}guides/examples/): 独立 SDK 模板与官方动态应用源码索引。`);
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

export function rewriteMarkdownLinks(markdown, articleSource, articleUrl, sources, site) {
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
        const resolved = resolveLink(href, articleSource, sources);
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

function buildLlmsFullTxt(catalog, site) {
  const prioritySections = new Set(['getting-started', 'guides', 'reference', 'troubleshooting']);
  const sources = sourceMap(catalog);
  const parts = [
    '# SiFli-EPD-Platform Consolidated Developer Documentation',
    '',
    `Source: ${site.url}`,
    ''
  ];
  for (const article of catalog.articles) {
    if (!prioritySections.has(article.section)) continue;
    const raw = fs.readFileSync(path.join(repositoryRoot, article.source), 'utf8');
    const { body } = parseDocument(raw);
    const rewritten = rewriteMarkdownLinks(body.trim(), article.source, article.url, sources, site);
    parts.push(`---`, '', `<!-- Source: ${article.source} | URL: ${site.url}${article.url.slice(1)} -->`, '', rewritten, '');
  }
  return parts.join('\n');
}

export function prepare() {
  const isCi = Boolean(process.env.CI && process.env.CI !== '0' && process.env.CI !== 'false');
  const apiData = syncApiIndex({ writeMarkdown: !isCi });
  const catalog = loadCatalog();
  if (path.dirname(generatedRoot) !== docsRoot || path.basename(generatedRoot) !== '.generated') {
    throw new Error('Invalid generated directory');
  }
  fs.rmSync(generatedRoot, { recursive: true, force: true });
  fs.mkdirSync(generatedRoot, { recursive: true });

  const outputs = new Set();
  const writePage = (url, body) => {
    const target = path.join(generatedRoot, url, 'index.md');
    if (outputs.has(target)) throw new Error(`Output collision: ${url}`);
    outputs.add(target);
    fs.mkdirSync(path.dirname(target), { recursive: true });
    fs.writeFileSync(target, body, 'utf8');
  };

  for (const article of catalog.articles) {
    const siblings = catalog.articles.filter((entry) => entry.section === article.section);
    const position = siblings.indexOf(article);
    const neighbor = (entry) => (entry ? { text: entry.title, link: entry.url } : false);
    const raw = fs.readFileSync(path.join(repositoryRoot, article.source), 'utf8');
    const { meta, body: original } = parseDocument(raw);
    const body = replaceLeadingH1(original, article.title);
    const description = article.description || (typeof meta.description === 'string' ? meta.description : '');
    const fm = {
      title: article.title,
      ...(description ? { description } : {}),
      sourcePath: article.source,
      section: article.section,
      group: article.group,
      groupTitle: article.groupTitle,
      prev: neighbor(siblings[position - 1]),
      next: neighbor(siblings[position + 1])
    };
    writePage(article.url, frontmatter(fm, body));
  }

  const groupTable = (group) => {
    const rows = catalog.articles
      .filter((entry) => entry.group === group.id)
      .map((entry) => `| [${entry.title}](${entry.url}) | ${entry.description || ''} |`);
    return ['| 文档 | 摘要 |', '| --- | --- |', ...rows].join('\n');
  };

  for (const section of catalog.sections) {
    const groups = section.groups.map((id) => catalog.groups.find((group) => group.id === id));
    const parts = [`# ${section.title}`];
    if (section.description) parts.push(section.description);
    for (const group of groups) {
      if (groups.length > 1) {
        parts.push(`## ${group.title}`);
        if (group.description) parts.push(group.description);
      }
      parts.push(groupTable(group));
      if (groups.length > 1) {
        const groupUrl = `/${section.id}/${group.id}/`;
        if (!outputs.has(path.join(generatedRoot, groupUrl, 'index.md'))) {
          const groupBody = [`# ${group.title}`, ...(group.description ? [group.description] : []), groupTable(group)].join('\n\n');
          writePage(groupUrl, frontmatter({
            title: group.title,
            ...(group.description ? { description: group.description } : {}),
            section: section.id,
            prev: false,
            next: false
          }, groupBody));
        }
      }
    }
    if (section.id === 'guides') {
      parts.push('## 示例与模板', '查看独立开发模板与官方动态应用源码索引：[示例与模板](/guides/examples/)。');
      writePage('/guides/examples/', frontmatter({
        title: '示例与模板',
        description: '面向独立 epd-app-sdk 的入门模板与仓库内完整动态应用源码索引。',
        section: 'guides',
        group: 'examples',
        groupTitle: '示例与模板',
        prev: false,
        next: false
      }, buildExamplesPage(catalog.examples)));
    }
    writePage(`/${section.id}/`, frontmatter({
      title: section.title,
      ...(section.description ? { description: section.description } : {}),
      section: section.id,
      prev: false,
      next: false
    }, parts.join('\n\n')));
  }

  const rawIndex = fs.readFileSync(path.join(docsRoot, 'index.md'), 'utf8');
  const parsedIndex = parseDocument(rawIndex);
  const indexMeta = {
    ...parsedIndex.meta,
    stats: {
      firmwareExports: apiData.firmware_rtm_total.toLocaleString('en-US'),
      publicHeaders: Object.keys(apiData.headers).length
    }
  };
  fs.writeFileSync(path.join(generatedRoot, 'index.md'), frontmatter(indexMeta, parsedIndex.body), 'utf8');
  const publicRoot = path.join(generatedRoot, 'public');
  fs.cpSync(path.join(docsRoot, 'public'), publicRoot, { recursive: true });

  for (const component of catalog.components) {
    const from = path.join(repositoryRoot, path.dirname(component.source), 'assets');
    if (!listFiles(from).length) continue;
    const article = catalog.articles.find((entry) => entry.source === component.source);
    fs.cpSync(from, path.join(publicRoot, article.url, 'assets'), { recursive: true });
  }

  const target = location(process.env.DOCS_SITE_URL);
  fs.mkdirSync(path.join(publicRoot, 'schema'), { recursive: true });
  fs.writeFileSync(path.join(publicRoot, 'api-index.json'), JSON.stringify(apiData, null, 2) + '\n', 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'schema/app.schema.json'), JSON.stringify(extractAppSchema(), null, 2) + '\n', 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'llms.txt'), buildLlmsTxt(catalog, target, apiData), 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'llms-full.txt'), buildLlmsFullTxt(catalog, target), 'utf8');
  fs.writeFileSync(path.join(publicRoot, 'build-manifest.json'), JSON.stringify({
    base: target.base,
    articles: catalog.articles,
    pages: outputs.size + 2,
    components: catalog.components.map((entry) => entry.source)
  }, null, 2) + '\n', 'utf8');

  console.log(`Prepared ${catalog.articles.length} articles (${catalog.components.length} component READMEs), llms.txt, api-index.json, and app.schema.json.`);
  return catalog;
}

if (process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href) prepare();
