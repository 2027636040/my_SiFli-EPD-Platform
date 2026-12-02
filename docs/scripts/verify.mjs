import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { load } from 'cheerio';
import { pathToFileURL } from 'node:url';
import MiniSearch from 'minisearch';
import { docsRoot, repositoryRoot, repository, listFiles, loadCatalog, location } from './catalog.mjs';
import { parseDocument, extractMarkdownLinks } from './prepare.mjs';
import {
  buildApiData,
  renderApiIndexMarkdown,
  readMainElfRtmInfo,
  readFirmwareExportsBaseline,
  FIRMWARE_EXPORTS_BASELINE_PATH
} from './gen-api-index.mjs';
import { classifyAndValidateDocJsonBlock, loadManifestSchema } from './manifest-validator.mjs';
import {
  FORBIDDEN_PATTERNS,
  stripPsStringsAndComments,
  extractFencedBlocks,
  extractAndVerifyContainers,
  buildCHeaderAllowlists,
  verifyCSnippetIncludes,
  buildCSymbolAllowlists,
  verifyCSnippetSymbols,
  collectSupplementalFiles
} from './doc-gates.mjs';
import { tokenize } from '../.vitepress/search.mjs';

const destination = path.join(docsRoot, '.vitepress/dist');
const catalog = loadCatalog({ requireEn: true });
const site = location(process.env.DOCS_SITE_URL);
const pages = new Map(listFiles(destination).filter((file) => file.endsWith('.html')).map((file) => [file, load(fs.readFileSync(file, 'utf8'))]));
const manifest = JSON.parse(fs.readFileSync(path.join(destination, 'build-manifest.json'), 'utf8'));
assert.equal(pages.size, manifest.pages, `Rendered HTML page count (${pages.size}) did not match manifest (${manifest.pages})`);
assert.equal(manifest.articles.length, catalog.articles.length);

// 1. Machine-readable AI & SDK artifacts exist across zh/en, have no UTF-8 BOM, and match Single Source of Truth
const hasUtf8Bom = (buf) => buf.length >= 3 && buf[0] === 0xef && buf[1] === 0xbb && buf[2] === 0xbf;
for (const asset of ['llms.txt', 'llms-full.txt', 'en/llms.txt', 'en/llms-full.txt', 'api-index.json', 'schema/app.schema.json', 'sitemap.xml']) {
  const full = path.join(destination, asset);
  assert.ok(fs.existsSync(full), `Missing published artifact: ${asset}`);
  const buf = fs.readFileSync(full);
  assert.ok(buf.length > 100, `Published artifact unexpectedly small: ${asset}`);
  assert.ok(!hasUtf8Bom(buf), `UTF-8 BOM is forbidden in published artifact: ${asset}`);
}
for (const [htmlFile, $] of pages) {
  assert.ok(!hasUtf8Bom(fs.readFileSync(htmlFile)), `UTF-8 BOM is forbidden in HTML output: ${htmlFile}`);
  const docWithoutCode = $('.vp-doc').clone();
  docWithoutCode.find('pre, code').remove();
  assert.ok(
    !/:::/u.test(docWithoutCode.text()),
    `${path.relative(destination, htmlFile)}: raw ":::" container marker leaked into rendered HTML`
  );
}

const zhLlmsFull = fs.readFileSync(path.join(destination, 'llms-full.txt'), 'utf8');
assert.match(zhLlmsFull, /^# SiFli-EPD-Platform 开发者文档全量合集（中文）\n\n来源：/u,
  'Chinese dist/llms-full.txt header must be localized in Chinese');
const enLlmsFull = fs.readFileSync(path.join(destination, 'en/llms-full.txt'), 'utf8');
assert.match(enLlmsFull, /^# SiFli-EPD-Platform Consolidated Developer Documentation \(English\)\n\nSource: /u,
  'English dist/en/llms-full.txt header must be in English');

const apiData = buildApiData();
const publishedApiIndex = JSON.parse(fs.readFileSync(path.join(destination, 'api-index.json'), 'utf8'));
assert.deepEqual(publishedApiIndex, apiData, 'Published api-index.json drifted from gen-api-index.mjs buildApiData()');

const publishedSchema = JSON.parse(fs.readFileSync(path.join(destination, 'schema/app.schema.json'), 'utf8'));
const repoSchema = loadManifestSchema();
assert.deepEqual(publishedSchema, repoSchema, 'Published app.schema.json drifted from tools/app.schema.json');

assert.ok(fs.existsSync(FIRMWARE_EXPORTS_BASELINE_PATH), 'Missing docs/data/firmware-exports-baseline.json');
const baseline = readFirmwareExportsBaseline();
assert.ok(baseline && Array.isArray(baseline.exports), 'Invalid docs/data/firmware-exports-baseline.json');
assert.equal(baseline.export_count, baseline.exports.length, 'firmware-exports-baseline.json export_count mismatch');
assert.deepEqual(baseline.exports, [...new Set(baseline.exports)].sort(), 'firmware-exports-baseline.json exports must be sorted unique symbols');

const elfInfo = readMainElfRtmInfo();
if (elfInfo && !elfInfo.hasInputTestExport) {
  assert.equal(
    elfInfo.total,
    baseline.export_count,
    `main.elf RTMSymTab (${elfInfo.total}) drifted from firmware-exports-baseline.json (${baseline.export_count}) — run node docs/scripts/gen-api-index.mjs`
  );
  assert.deepEqual(
    elfInfo.symbols,
    baseline.exports,
    'main.elf RTMSymTab symbol list drifted from firmware-exports-baseline.json — run node docs/scripts/gen-api-index.mjs'
  );
}

for (const [locale, relPath] of [
  ['zh', 'content/reference/api-index.md'],
  ['en', 'content-en/reference/api-index.md']
]) {
  const expectedApiMd = renderApiIndexMarkdown(apiData, locale);
  const actualApiMd = fs.readFileSync(path.join(docsRoot, relPath), 'utf8').replace(/\r\n/g, '\n');
  assert.equal(actualApiMd, expectedApiMd, `docs/${relPath} is out of sync with gen-api-index.mjs`);
}

const rtmTotalStr = apiData.firmware_rtm_total.toLocaleString('en-US');
const archSvgZh = fs.readFileSync(path.join(docsRoot, 'public/assets/system-architecture.svg'), 'utf8');
assert.ok(archSvgZh.includes(`${rtmTotalStr} 固件导出符号`), `system-architecture.svg missing "${rtmTotalStr} 固件导出符号"`);
const archSvgEn = fs.readFileSync(path.join(docsRoot, 'public/assets/system-architecture-en.svg'), 'utf8');
assert.ok(archSvgEn.includes(`${rtmTotalStr} Firmware Exports`), `system-architecture-en.svg missing "${rtmTotalStr} Firmware Exports"`);
assert.ok(!/\p{Script=Han}/u.test(archSvgEn), 'system-architecture-en.svg must not contain untranslated Chinese characters');

for (const homeRel of ['index.html', 'en/index.html']) {
  const homeHtml = pages.get(path.join(destination, homeRel));
  assert.ok(homeHtml && homeHtml.html().includes(rtmTotalStr),
    `${homeRel} firmware export stat drifted from apiData.firmware_rtm_total`);
}

// 2. Internal link, anchor & locale isolation integrity across all generated HTML pages
let checkedLinks = 0;
for (const [file, $] of pages) {
  const relative = path.relative(destination, file).split(path.sep).join('/');
  const isEnPage = relative.startsWith('en/');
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
    if (isEnPage && $(element).closest('.vp-doc').length && pages.has(absolute)) {
      assert.ok(
        targetPath.startsWith('en/'),
        `${relative}: English content link leaked to Chinese route (${href})`
      );
    }
    checkedLinks++;
  }
}

// 2b. Machine-readable Markdown link, anchor & sanitization integrity (zh + en llms.txt & llms-full.txt)
let checkedLlmsLinks = 0;
for (const asset of ['llms.txt', 'llms-full.txt', 'en/llms.txt', 'en/llms-full.txt']) {
  const isEnLlms = asset.startsWith('en/');
  const mdText = fs.readFileSync(path.join(destination, asset), 'utf8');
  for (const [pattern, reason] of FORBIDDEN_PATTERNS) {
    assert.ok(!pattern.test(mdText), `dist/${asset}: ${reason} (${pattern})`);
  }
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
    if (isEnLlms && pages.has(absolute)) {
      assert.ok(targetPath.startsWith('en/'), `${asset}:${line}: English llms link leaked to Chinese page: ${href}`);
    }
    checkedLlmsLinks++;
  }
}

// 3. Docs-as-Code quality & deep 1:1 bilingual structural symmetry gates
const cHeaderAllowlists = buildCHeaderAllowlists();
const cSymbolAllowlists = buildCSymbolAllowlists(apiData);

let checkedJsonBlocks = 0;
let checkedCBlocks = 0;
const psSnippets = [];

for (const article of catalog.articles) {
  const siblings = catalog.articles.filter((entry) => entry.section === article.section);
  const position = siblings.indexOf(article);
  const isInternalOrComponent = Boolean(article.component) || article.section === 'architecture' || article.section === 'contributing';

  const blocksByLocale = {};
  const domShapeByLocale = {};

  for (const locale of ['zh', 'en']) {
    const isEn = locale === 'en';
    const routeUrl = isEn ? article.urlEn : article.url;
    const srcRel = isEn ? article.sourceEn : article.source;
    const expectedTitle = isEn ? article.titleEn : article.title;

    const $ = pages.get(path.join(destination, routeUrl, 'index.html'));
    assert.ok($, `Missing rendered article ${routeUrl}`);
    const heading = $('.vp-doc h1').clone();
    heading.find('.header-anchor').remove();
    assert.equal(heading.text().trim(), expectedTitle, `Rendered H1 mismatch (${locale}): ${article.id}`);
    assert.ok($(`a[href="${repository}/blob/main/${srcRel}"]`).length, `Missing source link ${srcRel}`);

    if (isEn) {
      for (const h of $('.vp-doc h1, .vp-doc h2, .vp-doc h3, .vp-doc h4').toArray()) {
        const clone = $(h).clone();
        clone.find('.header-anchor, code').remove();
        const text = clone.text().trim();
        assert.ok(!/\p{Script=Han}/u.test(text), `${srcRel}: untranslated Chinese heading in English article: "${text}"`);
      }
    }

    for (const tbl of $('.vp-doc table').toArray()) {
      assert.ok($(tbl).parent().hasClass('epd-table-scroll'), `${srcRel}: table missing .epd-table-scroll responsive wrapper`);
    }

    domShapeByLocale[locale] = {
      headings: $('.vp-doc h1, .vp-doc h2, .vp-doc h3, .vp-doc h4')
        .toArray()
        .map((el) => el.tagName.toLowerCase()),
      tables: $('.vp-doc table')
        .toArray()
        .map((tbl) => ({
          headers: $(tbl).find('thead th').length,
          rows: $(tbl).find('tr').length
        })),
      callouts: $('.vp-doc .custom-block')
        .toArray()
        .map((el) => (el.attribs.class || '').split(/\s+/).filter((c) => c && c !== 'custom-block').sort().join(' '))
    };

    const neighbors = [siblings[position - 1], siblings[position + 1]]
      .filter(Boolean)
      .map((entry) => site.base + (isEn ? entry.urlEn : entry.url).slice(1));
    assert.deepEqual($('.VPDocFooter .prev-next a').toArray().map((entry) => entry.attribs.href), neighbors, `Incorrect neighbors (${locale}): ${article.id}`);

    const raw = fs.readFileSync(path.join(repositoryRoot, srcRel), 'utf8').replace(/\r\n/g, '\n');
    const { body } = parseDocument(raw);

    extractAndVerifyContainers(body, srcRel);

    let blocks;
    try {
      blocks = extractFencedBlocks(body);
    } catch (err) {
      assert.fail(`${srcRel}: ${err.message}`);
    }
    blocksByLocale[locale] = blocks;

    for (const [pattern, reason] of FORBIDDEN_PATTERNS) {
      assert.ok(!pattern.test(body), `${srcRel}: ${reason} (${pattern})`);
    }

    const code = $('pre code').toArray().map((element) => $(element).text()).join('\n');
    for (const block of blocks) {
      const snippet = block.lines.join('\n').trim();
      const lang = block.lang;
      if (lang === 'json') {
        let parsed;
        try {
          parsed = JSON.parse(snippet);
        } catch (error) {
          assert.fail(`${srcRel}:${block.startLine}: invalid JSON code block: ${error.message}`);
        }
        const schemaErrs = classifyAndValidateDocJsonBlock(parsed, repoSchema);
        assert.equal(
          schemaErrs.length,
          0,
          `${srcRel}:${block.startLine}: JSON block violated schema:\n  - ${schemaErrs.join('\n  - ')}`
        );
        checkedJsonBlocks++;
      } else if (lang === 'c' && snippet) {
        verifyCSnippetIncludes(snippet, `${srcRel}:${block.startLine}`, isInternalOrComponent, cHeaderAllowlists);
        verifyCSnippetSymbols(snippet, `${srcRel}:${block.startLine}`, isInternalOrComponent, cSymbolAllowlists);
        checkedCBlocks++;
      } else if ((lang === 'powershell' || lang === 'pwsh' || lang === 'ps1') && snippet) {
        for (let ln = 0; ln < block.lines.length; ln++) {
          const bare = stripPsStringsAndComments(block.lines[ln]);
          assert.ok(!/<[^>\n]+>/.test(bare), `${srcRel}: unquoted <placeholder> in PowerShell block breaks parser: ${block.lines[ln].trim()}`);
        }
        psSnippets.push({ source: srcRel, code: snippet });
      }
      if (snippet) assert.ok(code.includes(snippet), `Code example changed (${locale}): ${article.id}`);
    }
  }

  // Enforce deep 1:1 structural parity between Chinese and English mirrors
  assert.deepEqual(
    blocksByLocale.en.map((b) => b.lang),
    blocksByLocale.zh.map((b) => b.lang),
    `${article.id}: fenced code-block language sequence mismatch between zh and en`
  );
  assert.deepEqual(
    domShapeByLocale.en.headings,
    domShapeByLocale.zh.headings,
    `${article.id}: heading hierarchy mismatch between zh (${domShapeByLocale.zh.headings.join(',')}) and en (${domShapeByLocale.en.headings.join(',')})`
  );
  assert.deepEqual(
    domShapeByLocale.en.tables,
    domShapeByLocale.zh.tables,
    `${article.id}: table count or row/column count mismatch between zh and en`
  );
  assert.deepEqual(
    domShapeByLocale.en.callouts,
    domShapeByLocale.zh.callouts,
    `${article.id}: custom-block callout sequence mismatch between zh and en`
  );
}

// Also run forbidden-pattern & code-block gates on supplemental files (including modules/*/README.md & docs/examples/**/*.md)
for (const rel of collectSupplementalFiles()) {
  const full = path.join(repositoryRoot, rel);
  if (!fs.existsSync(full)) continue;
  const text = fs.readFileSync(full, 'utf8').replace(/\r\n/g, '\n');
  for (const [pattern, reason] of FORBIDDEN_PATTERNS) {
    assert.ok(!pattern.test(text), `${rel}: ${reason} (${pattern})`);
  }
  if (rel.endsWith('.md')) {
    const { body } = parseDocument(text);
    extractAndVerifyContainers(body, rel);
    const blocks = extractFencedBlocks(body);
    const isInternalOrModule = rel.startsWith('modules/') || rel.includes('managed_operation');
    for (const block of blocks) {
      const snippet = block.lines.join('\n').trim();
      const lang = block.lang;
      if (lang === 'json' && snippet) {
        let parsed;
        try {
          parsed = JSON.parse(snippet);
        } catch (error) {
          assert.fail(`${rel}:${block.startLine}: invalid JSON code block: ${error.message}`);
        }
        const schemaErrs = classifyAndValidateDocJsonBlock(parsed, repoSchema);
        assert.equal(
          schemaErrs.length,
          0,
          `${rel}:${block.startLine}: JSON block violated schema:\n  - ${schemaErrs.join('\n  - ')}`
        );
        checkedJsonBlocks++;
      } else if (lang === 'c' && snippet) {
        verifyCSnippetIncludes(snippet, `${rel}:${block.startLine}`, isInternalOrModule, cHeaderAllowlists);
        verifyCSnippetSymbols(snippet, `${rel}:${block.startLine}`, isInternalOrModule, cSymbolAllowlists);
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

// Run ARM GCC cross-compiler syntax check on complete zh + en C examples when Python + toolchain + firmware profile exist
const pyBin = ['python3', 'python'].find((cmd) => {
  const probe = spawnSync(cmd, ['--version'], { encoding: 'utf8' });
  return !probe.error && probe.status === 0;
});
if (pyBin) {
  const cCheck = spawnSync(pyBin, [path.join(docsRoot, 'scripts/check-c-examples.py')], { encoding: 'utf8', env: process.env });
  assert.equal(cCheck.status, 0, `ARM GCC C example syntax check failed:\n${(cCheck.stderr || cCheck.stdout || '').trim()}`);
  const pmHostCheck = spawnSync(pyBin, [path.join(docsRoot, 'scripts/test-power-example-host.py')], { encoding: 'utf8', env: process.env });
  assert.equal(pmHostCheck.status, 0, `Power-management stop-drain host test failed:\n${(pmHostCheck.stderr || pmHostCheck.stdout || '').trim()}`);
} else if (process.env.DOCS_REQUIRE_C_CHECK === '1') {
  assert.fail('DOCS_REQUIRE_C_CHECK=1 requires python3/python to execute C documentation gates');
}

// 4. Bilingual Search index verification (separate root/zh and en chunks)
const indexes = listFiles(path.join(destination, 'assets')).filter((file) => path.basename(file).startsWith('@localSearchIndex') && file.endsWith('.js'));
let records = 0;
const indexedPages = new Set();
let verifiedZhIndex = false;
let verifiedEnIndex = false;
for (const file of indexes) {
  const baseName = path.basename(file);
  const serialized = (await import(pathToFileURL(file).href)).default;
  if (typeof serialized !== 'string') continue;
  const index = MiniSearch.loadJSON(serialized, { fields: ['title', 'titles', 'text'], storeFields: ['title', 'titles'], tokenize });
  records += index.documentCount;
  for (const id of Object.values(JSON.parse(serialized).documentIds)) indexedPages.add(id.split('#')[0]);
  if (baseName.startsWith('@localSearchIndexroot')) {
    assert.ok(index.search('阅读字体', { combineWith: 'AND' }).some((result) => result.id.includes('/architecture/components/font/')), 'Chinese component search failed');
    assert.ok(index.search('crf_create', { combineWith: 'AND' }).length, 'Chinese API search failed');
    assert.ok(index.search('missing_import', { combineWith: 'AND' }).length, 'Chinese reason code search failed');
    assert.ok(index.search('epd_compute_pipe_open', { combineWith: 'AND' }).length, 'Chinese pipe API search failed');
    verifiedZhIndex = true;
  } else if (baseName.startsWith('@localSearchIndexen')) {
    assert.ok(index.search('reader font', { combineWith: 'AND' }).some((result) => result.id.includes('/en/architecture/components/font/')), 'English component search failed');
    assert.ok(index.search('sleep lock', { combineWith: 'AND' }).some((result) => result.id.includes('/en/guides/services/power-management/')), 'English sleep lock search failed');
    assert.ok(index.search('crf_create', { combineWith: 'AND' }).length, 'English API search failed');
    assert.ok(index.search('missing_import', { combineWith: 'AND' }).length, 'English reason code search failed');
    assert.ok(index.search('epd_compute_pipe_open', { combineWith: 'AND' }).length, 'English pipe API search failed');
    verifiedEnIndex = true;
  }
}
assert.ok(verifiedZhIndex && verifiedEnIndex, 'Expected both root (zh) and en MiniSearch locale indexes');
assert.ok(records > catalog.articles.length * 2, 'Missing bilingual search index records');
for (const article of catalog.articles) {
  assert.ok(indexedPages.has(site.base + article.url.slice(1)), `Chinese article absent from search: ${article.id}`);
  assert.ok(indexedPages.has(site.base + article.urlEn.slice(1)), `English article absent from search: ${article.id}`);
}

const sitemap = load(fs.readFileSync(path.join(destination, 'sitemap.xml'), 'utf8'), { xmlMode: true });
const sitemapUrls = new Set(sitemap('loc').toArray().map((element) => sitemap(element).text()));
for (const url of sitemapUrls) {
  assert.ok(url.startsWith(site.url), `Sitemap URL escaped publication directory: ${url}`);
}
for (const article of catalog.articles) {
  assert.ok(sitemapUrls.has(site.url + article.url.slice(1)), `Missing Chinese article in sitemap: ${article.url}`);
  assert.ok(sitemapUrls.has(site.url + article.urlEn.slice(1)), `Missing English article in sitemap: ${article.urlEn}`);
}

console.log(`Verified ${pages.size} bilingual pages, ${checkedLinks} HTML links, ${checkedLlmsLinks} llms links, ${catalog.articles.length * 2} article mirrors, ${checkedJsonBlocks} JSON blocks, ${checkedCBlocks} C blocks, ${psSnippets.length} PowerShell blocks, and ${records} search sections.`);
