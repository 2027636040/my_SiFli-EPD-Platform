import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { load } from 'cheerio';
import { pathToFileURL } from 'node:url';
import MiniSearch from 'minisearch';
import { docsRoot, repositoryRoot, repository, listFiles, loadCatalog, location } from './catalog.mjs';
import { parseDocument, extractMarkdownLinks } from './prepare.mjs';
import { buildApiData, renderApiIndexMarkdown, readMainElfRtmInfo, BASELINE_FIRMWARE_RTM_TOTAL } from './gen-api-index.mjs';
import { tokenize } from '../.vitepress/search.mjs';

const destination = path.join(docsRoot, '.vitepress/dist');
const catalog = loadCatalog();
const site = location(process.env.DOCS_SITE_URL);
const pages = new Map(listFiles(destination).filter((file) => file.endsWith('.html')).map((file) => [file, load(fs.readFileSync(file, 'utf8'))]));
const manifest = JSON.parse(fs.readFileSync(path.join(destination, 'build-manifest.json'), 'utf8'));
assert.equal(pages.size, manifest.pages, 'Missing generated pages');
assert.equal(manifest.articles.length, catalog.articles.length);

// 1. Machine-readable AI & SDK artifacts exist, have no UTF-8 BOM, and api-index.md matches source
const hasUtf8Bom = (buf) => buf.length >= 3 && buf[0] === 0xef && buf[1] === 0xbb && buf[2] === 0xbf;
for (const asset of ['llms.txt', 'llms-full.txt', 'api-index.json', 'schema/app.schema.json', 'sitemap.xml']) {
  const full = path.join(destination, asset);
  assert.ok(fs.existsSync(full), `Missing published artifact: ${asset}`);
  const buf = fs.readFileSync(full);
  assert.ok(buf.length > 100, `Published artifact unexpectedly small: ${asset}`);
  assert.ok(!hasUtf8Bom(buf), `UTF-8 BOM is forbidden in published artifact: ${asset}`);
}
for (const [htmlFile] of pages) {
  assert.ok(!hasUtf8Bom(fs.readFileSync(htmlFile)), `UTF-8 BOM is forbidden in HTML output: ${htmlFile}`);
}
JSON.parse(fs.readFileSync(path.join(destination, 'api-index.json'), 'utf8'));
const publishedSchema = JSON.parse(fs.readFileSync(path.join(destination, 'schema/app.schema.json'), 'utf8'));
const repoSchema = JSON.parse(fs.readFileSync(path.join(repositoryRoot, 'tools/app.schema.json'), 'utf8'));
assert.deepEqual(publishedSchema, repoSchema, 'Published app.schema.json drifted from tools/app.schema.json');

const apiData = buildApiData();
const elfInfo = readMainElfRtmInfo();
if (elfInfo && !elfInfo.hasInputTestExport) {
  assert.equal(elfInfo.total, BASELINE_FIRMWARE_RTM_TOTAL,
    `main.elf RTMSymTab (${elfInfo.total}) drifted from BASELINE_FIRMWARE_RTM_TOTAL (${BASELINE_FIRMWARE_RTM_TOTAL})`);
}
const expectedApiMd = renderApiIndexMarkdown(apiData);
const actualApiMd = fs.readFileSync(path.join(docsRoot, 'content/reference/api-index.md'), 'utf8').replace(/\r\n/g, '\n');
assert.equal(actualApiMd, expectedApiMd, 'docs/content/reference/api-index.md is out of sync with gen-api-index.mjs');

const archSvg = fs.readFileSync(path.join(docsRoot, 'public/assets/system-architecture.svg'), 'utf8');
const expectedExportStr = `${apiData.firmware_rtm_total.toLocaleString('en-US')} 固件导出符号`;
assert.ok(archSvg.includes(expectedExportStr), `system-architecture.svg missing "${expectedExportStr}"`);
const homeHtml = pages.get(path.join(destination, 'index.html'));
assert.ok(homeHtml && homeHtml.html().includes(apiData.firmware_rtm_total.toLocaleString('en-US')),
  'Home page firmware export stat drifted from apiData.firmware_rtm_total');

// 2. Internal link & anchor integrity across all generated HTML pages
let checkedLinks = 0;
for (const [file, $] of pages) {
  const relative = path.relative(destination, file).split(path.sep).join('/');
  const pageUrl = new URL(site.base + relative, site.origin);
  for (const element of $('a[href],link[href],script[src],img[src]').toArray()) {
    const href = $(element).attr('href') || $(element).attr('src');
    if (!href || /^(?:mailto:|tel:|data:|javascript:)/i.test(href)) continue;
    const target = new URL(href, pageUrl);
    if (target.origin !== site.origin) continue;
    assert.ok(target.pathname.startsWith(site.base), `${relative}: link escaped publication directory: ${href}`);
    let targetPath = decodeURIComponent(target.pathname.slice(site.base.length));
    if (targetPath.endsWith('/') || !targetPath) targetPath += 'index.html';
    const absolute = path.join(destination, targetPath);
    assert.ok(fs.existsSync(absolute), `${relative}: missing ${href}`);
    if (target.hash && pages.has(absolute)) {
      const id = decodeURIComponent(target.hash.slice(1));
      const found = pages.get(absolute)('[id]').toArray().some((entry) => entry.attribs.id === id);
      assert.ok(found, `${relative}: missing anchor ${href}`);
    }
    checkedLinks++;
  }
}

// 2b. Machine-readable Markdown link & anchor integrity (llms.txt & llms-full.txt)
let checkedLlmsLinks = 0;
for (const asset of ['llms.txt', 'llms-full.txt']) {
  const mdText = fs.readFileSync(path.join(destination, asset), 'utf8');
  const mdLinks = extractMarkdownLinks(mdText);
  assert.ok(mdLinks.length >= 20, `${asset}: expected canonical Markdown links`);
  for (const { href, line } of mdLinks) {
    if (/^(?:mailto:|tel:)/i.test(href)) continue;
    assert.ok(/^https?:\/\//i.test(href), `${asset}:${line}: non-canonical or relative link leaked: ${href}`);
    const target = new URL(href);
    if (target.origin !== site.origin) continue;
    assert.ok(!target.pathname.endsWith('.md'), `${asset}:${line}: raw .md link leaked: ${href}`);
    assert.ok(target.pathname.startsWith(site.base), `${asset}:${line}: link escaped publication directory: ${href}`);
    let targetPath = decodeURIComponent(target.pathname.slice(site.base.length));
    if (targetPath.endsWith('/') || !targetPath) targetPath += 'index.html';
    const absolute = path.join(destination, targetPath);
    assert.ok(fs.existsSync(absolute), `${asset}:${line}: missing target ${href}`);
    if (target.hash && pages.has(absolute)) {
      const id = decodeURIComponent(target.hash.slice(1));
      const found = pages.get(absolute)('[id]').toArray().some((entry) => entry.attribs.id === id);
      assert.ok(found, `${asset}:${line}: missing anchor ${href}`);
    }
    checkedLlmsLinks++;
  }
}

// 3. Docs-as-Code quality gates across all authored articles + supplemental docs
const FORBIDDEN_PATTERNS = [
  [/\b10\.\d{1,3}\.\d{1,3}\.\d{1,3}\b/, 'Internal intranet 10.x IP leaked'],
  [/\b172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3}\b/, 'Internal intranet 172.16-31.x IP leaked'],
  [/\/mnt\/[a-z]\/program\//i, 'Private developer workstation WSL path leaked'],
  [/[A-Za-z]:\\(?:Users|program)\\/i, 'Private developer Windows workstation path leaked'],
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
  [/\b1,56[19]\b/, 'Outdated firmware RTMSymTab export count (current baseline is 1,570)'],
  [/\b(?:RR_FORMAT_RGB565|RR_BLIT_RGB565|RR_SCALE_GRAY4_TO_RGB565|fill_rgb565)\b/, 'Removed RGB565 reader-render symbol'],
  [/\bEPD_APP_ABI_VERSION\b/, 'Fabricated macro EPD_APP_ABI_VERSION (use EPD_APP_ABI)'],
  [/\bepd_app_service_(?:register|request_ui_step)\b/, 'Fabricated service API'],
  [/\bforbidden_import\b/, 'Fabricated reason_code forbidden_import (use missing_import)'],
  [/\bepd_svg_render\b/, 'Uncompiled/unexported API epd_svg_render'],
  [/\bepd_json_delete\b/, 'Unexported API epd_json_delete'],
  [/\bepd_service_signal\b/, 'Fabricated service API epd_service_signal (use epd_service_wake)'],
  [/\bepd_checkpoint_(?:write|read)\b/, 'Fabricated checkpoint API epd_checkpoint_write/read (use epd_checkpoint_register + epd_checkpoint_changed)']
];

function stripPsStringsAndComments(line) {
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

function buildCSymbolAllowlists(data) {
  const appAllowed = new Set([
    ...Object.values(data.headers).flat(),
    ...data.runtime_auto_exports.cjson,
    ...data.runtime_auto_exports.libc,
    ...data.runtime_auto_exports.lvgl
  ]);
  const commonHeaders = listFiles(path.join(repositoryRoot, 'modules/common'))
    .filter((f) => f.endsWith('.h'))
    .map((f) => path.relative(repositoryRoot, f).split(path.sep).join('/'));
  for (const rel of new Set([...Object.keys(data.headers), ...commonHeaders])) {
    const full = path.join(repositoryRoot, rel);
    if (!fs.existsSync(full)) continue;
    const txt = fs.readFileSync(full, 'utf8').replace(/\/\*[\s\S]*?\*\//g, ' ').replace(/\/\/[^\n]*/g, ' ');
    for (const m of txt.matchAll(/#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) appAllowed.add(m[1]);
    for (const m of txt.matchAll(/\bstatic\s+inline\b[^{;]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) appAllowed.add(m[1]);
    if (rel.startsWith('modules/common/')) {
      for (const m of txt.matchAll(/\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) appAllowed.add(m[1]);
    }
  }
  const repoAllowed = new Set(appAllowed);
  for (const tree of ['src', 'components', 'modules']) {
    for (const f of listFiles(path.join(repositoryRoot, tree))) {
      if (!/\.[ch]$/.test(f)) continue;
      const txt = fs.readFileSync(f, 'utf8').replace(/\/\*[\s\S]*?\*\//g, ' ').replace(/\/\/[^\n]*/g, ' ');
      for (const m of txt.matchAll(/\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) repoAllowed.add(m[1]);
      for (const m of txt.matchAll(/#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)/g)) repoAllowed.add(m[1]);
    }
  }
  return { appAllowed, repoAllowed };
}

const { appAllowed: cAppAllowed, repoAllowed: cRepoAllowed } = buildCSymbolAllowlists(apiData);
const C_PLATFORM_CALL_PREFIX = /^(?:epd_|storage_|app_service_|app_memory_|app_package_|frontlight_|network_|system_time_|reading_font_|ui_settings_|ui_ai_|ui_speech_|speech_input_|crf_|cri_|crr_|crd_)/;

function verifyCSnippetSymbols(snippet, sourceLabel, isInternalSection) {
  const clean = snippet
    .replace(/\/\*[\s\S]*?\*\//g, ' ')
    .replace(/\/\/[^\n]*/g, ' ')
    .replace(/"(?:\\.|[^"\\])*"/g, '""');
  const localDefs = new Set(
    [...clean.matchAll(/\b(?:static\s+|extern\s+)?(?:const\s+)?[A-Za-z_][A-Za-z0-9_]*\s*\*?\s*([A-Za-z_][A-Za-z0-9_]*)\s*\([^;]*\)\s*\{/g)].map((m) => m[1])
  );
  const allow = isInternalSection ? cRepoAllowed : cAppAllowed;
  for (const m of clean.matchAll(/\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/g)) {
    const fn = m[1];
    if (!C_PLATFORM_CALL_PREFIX.test(fn) || localDefs.has(fn)) continue;
    assert.ok(
      allow.has(fn),
      `${sourceLabel}: C code block calls unknown or unexported API "${fn}()" (${isInternalSection ? 'not found in repository sources' : 'not exported in public app SDK headers'})`
    );
  }
}

function extractFencedBlocks(body) {
  const blocks = [];
  const lines = body.split('\n');
  let open = null;
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    if (!open) {
      const m = line.match(/^([ \t]*)(`{3,})([^\n]*)$/);
      if (m) {
        open = { indent: m[1], fence: m[2], info: m[3].trim().toLowerCase(), lines: [] };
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
  assert.equal(open, null, 'Unclosed code fence detected');
  return blocks;
}

let checkedJsonBlocks = 0;
let checkedCBlocks = 0;
const psSnippets = [];
for (const article of catalog.articles) {
  const $ = pages.get(path.join(destination, article.url, 'index.html'));
  assert.ok($, `Missing article ${article.url}`);
  const heading = $('.vp-doc h1').clone();
  heading.find('.header-anchor').remove();
  assert.equal(heading.text().trim(), article.title, `Rendered H1 mismatch: ${article.id}`);
  assert.ok($(`a[href="${repository}/blob/main/${article.source}"]`).length, `Missing source link ${article.source}`);

  for (const tbl of $('.vp-doc table').toArray()) {
    assert.ok($(tbl).parent().hasClass('epd-table-scroll'), `${article.id}: table missing .epd-table-scroll responsive wrapper`);
  }

  const siblings = catalog.articles.filter((entry) => entry.section === article.section);
  const position = siblings.indexOf(article);
  const neighbors = [siblings[position - 1], siblings[position + 1]].filter(Boolean).map((entry) => site.base + entry.url.slice(1));
  assert.deepEqual($('.VPDocFooter .prev-next a').toArray().map((entry) => entry.attribs.href), neighbors, `Incorrect neighbors: ${article.id}`);

  const raw = fs.readFileSync(path.join(repositoryRoot, article.source), 'utf8').replace(/\r\n/g, '\n');
  const { body } = parseDocument(raw);

  // Fence balance, JSON validation & code preservation (including indented fences)
  let blocks;
  try {
    blocks = extractFencedBlocks(body);
  } catch (err) {
    assert.fail(`${article.source}: ${err.message}`);
  }

  for (const [pattern, reason] of FORBIDDEN_PATTERNS) {
    assert.ok(!pattern.test(body), `${article.source}: ${reason} (${pattern})`);
  }

  const isInternalSection = article.section === 'architecture' || article.section === 'contributing';
  const code = $('pre code').toArray().map((element) => $(element).text()).join('\n');
  for (const block of blocks) {
    const snippet = block.lines.join('\n').trim();
    const lang = block.info.split(/\s+/)[0];
    if (lang === 'json') {
      try {
        JSON.parse(snippet);
      } catch (error) {
        assert.fail(`${article.source}: invalid JSON code block: ${error.message}`);
      }
      checkedJsonBlocks++;
    } else if (lang === 'c' && snippet) {
      verifyCSnippetSymbols(snippet, article.source, isInternalSection);
      checkedCBlocks++;
    } else if ((lang === 'powershell' || lang === 'pwsh' || lang === 'ps1') && snippet) {
      for (let ln = 0; ln < block.lines.length; ln++) {
        const bare = stripPsStringsAndComments(block.lines[ln]);
        assert.ok(!/<[^>\n]+>/.test(bare), `${article.source}: unquoted <placeholder> in PowerShell block breaks parser: ${block.lines[ln].trim()}`);
      }
      psSnippets.push({ source: article.source, code: snippet });
    }
    if (snippet) assert.ok(code.includes(snippet), `Code example changed: ${article.id}`);
  }
}

// Also run forbidden-pattern & code-block gates on supplemental Markdown files outside catalog.articles
const supplemental = [
  'README.md',
  'docs/index.md',
  'docs/.vitepress/theme/DocumentationHome.vue',
  'docs/public/assets/system-architecture.svg',
  'docs/data/catalog.json',
  'docs/data/examples.json',
  ...listFiles(path.join(docsRoot, 'examples'))
    .filter((f) => f.endsWith('.md'))
    .map((f) => path.relative(repositoryRoot, f).split(path.sep).join('/'))
];
for (const rel of supplemental) {
  const full = path.join(repositoryRoot, rel);
  if (!fs.existsSync(full)) continue;
  const text = fs.readFileSync(full, 'utf8').replace(/\r\n/g, '\n');
  for (const [pattern, reason] of FORBIDDEN_PATTERNS) {
    assert.ok(!pattern.test(text), `${rel}: ${reason} (${pattern})`);
  }
  if (rel.endsWith('.md')) {
    const { body } = parseDocument(text);
    const blocks = extractFencedBlocks(body);
    for (const block of blocks) {
      const snippet = block.lines.join('\n').trim();
      const lang = block.info.split(/\s+/)[0];
      if (lang === 'c' && snippet) {
        verifyCSnippetSymbols(snippet, rel, false);
        checkedCBlocks++;
      } else if ((lang === 'powershell' || lang === 'pwsh' || lang === 'ps1') && snippet) {
        for (let ln = 0; ln < block.lines.length; ln++) {
          const bare = stripPsStringsAndComments(block.lines[ln]);
          assert.ok(!/<[^>\n]+>/.test(bare), `${rel}: unquoted <placeholder> in PowerShell block breaks parser: ${block.lines[ln].trim()}`);
        }
        psSnippets.push({ source: rel, code: snippet });
      }
    }
  }
}

// Run real PowerShell AST parser ([Language.Parser]::ParseInput) when pwsh/powershell is available
const psBin = ['pwsh', 'powershell'].find((cmd) => {
  const probe = spawnSync(cmd, ['-NoProfile', '-NonInteractive', '-Command', '$PSVersionTable.PSVersion.Major'], { encoding: 'utf8' });
  return !probe.error && probe.status === 0;
});
if (psBin && psSnippets.length > 0) {
  const psScript = [
    '[Console]::InputEncoding = [System.Text.Encoding]::UTF8',
    '[Console]::OutputEncoding = [System.Text.Encoding]::UTF8',
    '$items = [Console]::In.ReadToEnd() | ConvertFrom-Json',
    '$failures = @()',
    'foreach ($it in $items) {',
    '  $tokens = $null; $errs = $null',
    '  [void][System.Management.Automation.Language.Parser]::ParseInput([string]$it.code, [ref]$tokens, [ref]$errs)',
    '  if ($errs -and $errs.Count -gt 0) {',
    '    $failures += "$($it.source): $($errs[0].Message) (line $($errs[0].Extent.StartLineNumber))"',
    '  }',
    '}',
    'if ($failures.Count -gt 0) { [Console]::Error.WriteLine(($failures -join "`n")); exit 1 }'
  ].join('\n');
  const res = spawnSync(psBin, ['-NoProfile', '-NonInteractive', '-Command', psScript], {
    input: JSON.stringify(psSnippets),
    encoding: 'utf8'
  });
  assert.equal(res.status, 0, `PowerShell AST syntax errors in documentation:\n${(res.stderr || res.stdout || '').trim()}`);
}

// Run ARM GCC cross-compiler syntax check on complete C examples when Python + toolchain + firmware profile exist
const pyBin = ['python3', 'python'].find((cmd) => {
  const probe = spawnSync(cmd, ['--version'], { encoding: 'utf8' });
  return !probe.error && probe.status === 0;
});
if (pyBin) {
  const cCheck = spawnSync(pyBin, [path.join(docsRoot, 'scripts/check-c-examples.py')], { encoding: 'utf8' });
  assert.equal(cCheck.status, 0, `ARM GCC C example syntax check failed:\n${(cCheck.stderr || cCheck.stdout || '').trim()}`);
}

// 4. Search index verification (Chinese + C identifier full & sub-token queries)
const indexes = listFiles(path.join(destination, 'assets')).filter((file) => path.basename(file).startsWith('@localSearchIndex') && file.endsWith('.js'));
let records = 0;
const indexedPages = new Set();
for (const file of indexes) {
  const serialized = (await import(pathToFileURL(file).href)).default;
  if (typeof serialized !== 'string') continue;
  const index = MiniSearch.loadJSON(serialized, { fields: ['title', 'titles', 'text'], storeFields: ['title', 'titles'], tokenize });
  records += index.documentCount;
  for (const id of Object.values(JSON.parse(serialized).documentIds)) indexedPages.add(id.split('#')[0]);
  assert.ok(index.search('阅读字体', { combineWith: 'AND' }).some((result) => result.id.includes('/architecture/components/font/')), 'Chinese component search failed');
  assert.ok(index.search('crf_create', { combineWith: 'AND' }).length, 'API search failed');
  assert.ok(index.search('missing_import', { combineWith: 'AND' }).length, 'Reason code search failed');
  assert.ok(index.search('epd_compute_pipe_open', { combineWith: 'AND' }).length, 'Component pipe API search failed');
}
assert.ok(records > catalog.articles.length, 'Missing search index');
for (const article of catalog.articles) {
  assert.ok(indexedPages.has(site.base + article.url.slice(1)), `Article absent from search: ${article.id}`);
}

const sitemap = load(fs.readFileSync(path.join(destination, 'sitemap.xml'), 'utf8'), { xmlMode: true });
for (const element of sitemap('loc').toArray()) {
  assert.ok(sitemap(element).text().startsWith(site.url), 'Sitemap URL escaped publication directory');
}

console.log(`Verified ${pages.size} pages, ${checkedLinks} HTML links, ${checkedLlmsLinks} llms links, ${catalog.articles.length} articles, ${checkedJsonBlocks} JSON blocks, ${checkedCBlocks} C blocks, ${psSnippets.length} PowerShell blocks, and ${records} search sections.`);
