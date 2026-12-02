import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { parse } from 'yaml';
import MiniSearch from 'minisearch';
import { loadCatalog, location, sourceMap, resolveLink, urlFor, slugify, repositoryRoot, docsRoot } from './catalog.mjs';
import {
  INCLUDE_TREES,
  EXTRA_HEADERS,
  EXCLUDED_HEADER_NAMES,
  FIRMWARE_EXPORTS_BASELINE_PATH,
  readFirmwareExportsBaseline,
  readMainElfRtmInfo,
  buildApiData,
  renderApiIndexMarkdown
} from './gen-api-index.mjs';
import { parseDocument, rewriteMarkdownLinks, extractMarkdownLinks } from './prepare.mjs';
import { validateManifest, classifyAndValidateDocJsonBlock, loadManifestSchema } from './manifest-validator.mjs';
import {
  FORBIDDEN_PATTERNS,
  extractFencedBlocks,
  extractAndVerifyContainers,
  extractMarkdownHeadings,
  extractMarkdownTables,
  buildCHeaderAllowlists,
  verifyCSnippetIncludes,
  buildCSymbolAllowlists,
  verifyCSnippetSymbols,
  collectSupplementalFiles
} from './doc-gates.mjs';
import { tokenize } from '../.vitepress/search.mjs';

test('publication base matches the COS directory and workflow watches source trees', () => {
  const workflow = parse(fs.readFileSync(path.join(repositoryRoot, '.github/workflows/deploy-docs.yml'), 'utf8'));
  const publisher = workflow.jobs.publish.steps.find((step) => step.uses === 'OpenSiFli/SiFliMirrorSync@v1');
  assert.equal(location(workflow.env.DOCS_SITE_URL).base, publisher.with.prefix);
  const pushPaths = workflow.on.push.paths;
  for (const requiredGlob of ['docs/**', 'src/**', 'components/**', 'modules/**', 'tools/**']) {
    assert.ok(pushPaths.includes(requiredGlob), `deploy-docs.yml missing push trigger path: ${requiredGlob}`);
  }
  for (const invalid of ['http://example.com/', 'https://name:secret@example.com/docs/', 'https://example.com/docs?q=1',
    'https://example.com/docs#part', 'https://example.com/a//b', 'https://example.com/a%2fb']) {
    assert.throws(() => location(invalid));
  }
});

test('all authored documents and component READMEs have unique 1:1 zh/en routes and non-empty groups', () => {
  const catalog = loadCatalog({ requireEn: true });
  assert.ok(catalog.articles.length >= 50, 'Expected substantial authored catalog');
  assert.equal(catalog.articles.filter((entry) => entry.component).length, catalog.components.length);
  assert.equal(new Set(catalog.articles.map((entry) => entry.url)).size, catalog.articles.length);
  assert.equal(new Set(catalog.articles.map((entry) => entry.urlEn)).size, catalog.articles.length);
  for (const section of catalog.sections) {
    assert.ok(section.titleEn && section.descriptionEn, `Missing English metadata on section: ${section.id}`);
  }
  for (const group of catalog.groups) {
    assert.ok(group.documents.length > 0, `Empty group: ${group.id}`);
    assert.ok(group.titleEn && group.descriptionEn, `Missing English metadata on group: ${group.id}`);
  }
  for (const entry of catalog.articles) {
    assert.equal(entry.urlEn, `/en${entry.url}`);
    assert.ok(entry.titleEn && entry.descriptionEn, `Missing English title/description on article: ${entry.id}`);
  }
  assert.equal(urlFor('getting-started/quick-start.md', 'getting-started'), '/getting-started/quick-start/');
  assert.equal(urlFor('user/user-guide.md', 'getting-started'), '/getting-started/user/user-guide/');
  assert.equal(urlFor('development/first-application.md', 'guides'), '/guides/development/first-application/');
  assert.equal(urlFor('components/font/README.md', 'architecture'), '/architecture/components/font/');
});

test('source-relative links resolve accurately across both zh and en locales', () => {
  const catalog = loadCatalog({ requireEn: false });
  const sourcesZh = sourceMap(catalog, 'zh');
  const sourcesEn = sourceMap(catalog, 'en');
  assert.equal(resolveLink('../architecture/architecture.md#双核', 'docs/content/user/user-guide.md', sourcesZh), '/architecture/architecture/#双核');
  assert.equal(resolveLink('include/font_wire.h', 'components/compute_reader_font/README.md', sourcesZh),
    'https://github.com/OpenSiFli/SiFli-EPD-Platform/blob/main/components/compute_reader_font/include/font_wire.h');
  assert.equal(resolveLink('../../public/assets/system-architecture.svg', 'docs/content/architecture/architecture.md', sourcesZh), '/assets/system-architecture.svg');

  assert.equal(
    resolveLink('../architecture/architecture.md#overview', 'docs/content-en/user/user-guide.md', sourcesEn, { locale: 'en' }),
    '/en/architecture/architecture/#overview'
  );
  assert.equal(
    resolveLink('/guides/examples/', 'docs/content-en/development/code-examples.md', sourcesEn, { locale: 'en' }),
    '/en/guides/examples/'
  );
  assert.equal(
    resolveLink('include/font_wire.h', 'docs/content-en/components/font/README.md', sourcesEn, {
      locale: 'en',
      fallbackSource: 'components/compute_reader_font/README.md'
    }),
    'https://github.com/OpenSiFli/SiFli-EPD-Platform/blob/main/components/compute_reader_font/include/font_wire.h'
  );
  assert.throws(() => resolveLink('./missing.md', 'docs/content/user/user-guide.md', sourcesZh));
  assert.equal(slugify('开关机、锁屏和返回'), '开关机锁屏和返回');
  assert.equal(slugify('2. Installer Error Code Dictionary (reason_code)'), '2-installer-error-code-dictionary-reason_code');
});

test('Chinese phrases, English terms, and C identifier sub-tokens are searchable in the browser', () => {
  const browserTokenize = new Function(`return (${tokenize.toString()})`)();
  const options = { fields: ['text'], tokenize: browserTokenize };
  const index = new MiniSearch(options);
  index.addAll([
    { id: 'font', text: '阅读字体的字形缓存由 ACPU 处理。' },
    { id: 'en_sleep', text: 'Acquire a sleep lock via epd_service_sleep_acquire before saving.' },
    { id: 'api', text: '应用接口 epd_app_request_full_refresh' }
  ]);
  const client = MiniSearch.loadJSON(JSON.stringify(index), options);
  assert.equal(client.search('字形缓存', { combineWith: 'AND' })[0].id, 'font');
  assert.equal(client.search('sleep lock', { combineWith: 'AND' })[0].id, 'en_sleep');
  assert.equal(client.search('sleep_acquire', { combineWith: 'AND' })[0].id, 'en_sleep');
  assert.equal(client.search('epd_app_request_full_refresh', { combineWith: 'AND' })[0].id, 'api');
  assert.equal(client.search('full_refresh', { combineWith: 'AND' })[0].id, 'api');
  assert.equal(client.search('不存在的功能', { combineWith: 'AND' }).length, 0);
});

test('gen-api-index header roots stay aligned with tools/build_app_sdk.py', () => {
  const sdkPy = fs.readFileSync(path.join(repositoryRoot, 'tools/build_app_sdk.py'), 'utf8');
  const treeBlock = sdkPy.match(/INCLUDE_TREES\s*=\s*\(([\s\S]*?)\n\)/);
  assert.ok(treeBlock, 'Missing INCLUDE_TREES in tools/build_app_sdk.py');
  const pyTrees = [...treeBlock[1].matchAll(/\(\s*'([^']+)'\s*,/g)].map((m) => m[1]);
  assert.deepEqual(INCLUDE_TREES, pyTrees);

  const extraBlock = sdkPy.match(/EXTRA_HEADERS\s*=\s*\(([\s\S]*?)\n\)/);
  assert.ok(extraBlock, 'Missing EXTRA_HEADERS in tools/build_app_sdk.py');
  const pyExtra = [...extraBlock[1].matchAll(/'([^']+)'/g)].map((m) => m[1]);
  assert.deepEqual(EXTRA_HEADERS, pyExtra);

  const exclBlock = sdkPy.match(/EXCLUDED_HEADER_NAMES\s*=\s*frozenset\(\{([\s\S]*?)\n\}\)/);
  assert.ok(exclBlock, 'Missing EXCLUDED_HEADER_NAMES in tools/build_app_sdk.py');
  const pyExcl = [...exclBlock[1].matchAll(/'([^']+)'/g)].map((m) => m[1]).sort();
  assert.deepEqual([...EXCLUDED_HEADER_NAMES].sort(), pyExcl, 'EXCLUDED_HEADER_NAMES drifted between gen-api-index.mjs and build_app_sdk.py');
});

test('preview server sets explicit UTF-8 charset on all text and data MIME types', () => {
  const previewSrc = fs.readFileSync(path.join(docsRoot, 'scripts/preview.mjs'), 'utf8');
  for (const ext of ['.html', '.txt', '.md', '.json', '.xml', '.js', '.mjs', '.css', '.svg']) {
    const escaped = ext.replace('.', '\\.');
    assert.match(previewSrc, new RegExp(`'${escaped}'\\s*:\\s*'[^']+charset=utf-8'`),
      `preview.mjs missing charset=utf-8 for ${ext}`);
  }
});

test('committed zh/en api-index.md, firmware-exports-baseline.json, and architecture SVGs stay synchronized', () => {
  assert.ok(fs.existsSync(FIRMWARE_EXPORTS_BASELINE_PATH), 'Missing docs/data/firmware-exports-baseline.json');
  const baseline = readFirmwareExportsBaseline();
  assert.equal(baseline.export_count, baseline.exports.length);
  const elfInfo = readMainElfRtmInfo();
  if (elfInfo && !elfInfo.hasInputTestExport) {
    assert.equal(elfInfo.total, baseline.export_count);
    assert.deepEqual(elfInfo.symbols, baseline.exports);
  }

  const data = buildApiData();
  const actualZh = fs.readFileSync(path.join(docsRoot, 'content/reference/api-index.md'), 'utf8').replace(/\r\n/g, '\n');
  const actualEn = fs.readFileSync(path.join(docsRoot, 'content-en/reference/api-index.md'), 'utf8').replace(/\r\n/g, '\n');
  assert.equal(actualZh, renderApiIndexMarkdown(data, 'zh'), 'docs/content/reference/api-index.md drifted from gen-api-index.mjs');
  assert.equal(actualEn, renderApiIndexMarkdown(data, 'en'), 'docs/content-en/reference/api-index.md drifted from gen-api-index.mjs');

  const rtmStr = data.firmware_rtm_total.toLocaleString('en-US');
  assert.ok(fs.readFileSync(path.join(docsRoot, 'public/assets/system-architecture.svg'), 'utf8').includes(`${rtmStr} 固件导出符号`));
  assert.ok(fs.readFileSync(path.join(docsRoot, 'public/assets/system-architecture-en.svg'), 'utf8').includes(`${rtmStr} Firmware Exports`));
});

test('markdown link rewriter canonicalizes zh and en llms-full.txt links without modifying code spans or fences', () => {
  const catalog = loadCatalog({ requireEn: false });
  const site = location('https://docs.sifli.com/projects/epd-platform/');
  const sample = [
    '详见 [SAP 格式](../reference/sap-format.md#stage-b)、[`epd_dev.py`](../../../tools/epd_dev.py)、[API JSON](/api-index.json) 与 [本节](#前置条件)。',
    '内联代码 `[fake](not-a-link.md)` 不应被改写。',
    '```markdown',
    '[fence-link](also-untouched.md)',
    '```'
  ].join('\n');

  const rewrittenZh = rewriteMarkdownLinks(
    sample,
    'docs/content/getting-started/quick-start.md',
    '/getting-started/quick-start/',
    sourceMap(catalog, 'zh'),
    site,
    { locale: 'zh' }
  );
  assert.ok(rewrittenZh.includes('[SAP 格式](https://docs.sifli.com/projects/epd-platform/reference/sap-format/#stage-b)'));
  assert.ok(rewrittenZh.includes('[`epd_dev.py`](https://github.com/OpenSiFli/SiFli-EPD-Platform/blob/main/tools/epd_dev.py)'));
  assert.ok(rewrittenZh.includes('[API JSON](https://docs.sifli.com/projects/epd-platform/api-index.json)'));
  assert.ok(rewrittenZh.includes('[本节](https://docs.sifli.com/projects/epd-platform/getting-started/quick-start/#前置条件)'));
  assert.equal(extractMarkdownLinks(rewrittenZh).length, 4);

  const rewrittenEn = rewriteMarkdownLinks(
    sample,
    'docs/content-en/getting-started/quick-start.md',
    '/en/getting-started/quick-start/',
    sourceMap(catalog, 'en'),
    site,
    { locale: 'en' }
  );
  assert.ok(rewrittenEn.includes('[SAP 格式](https://docs.sifli.com/projects/epd-platform/en/reference/sap-format/#stage-b)'));
  assert.ok(rewrittenEn.includes('[本节](https://docs.sifli.com/projects/epd-platform/en/getting-started/quick-start/#前置条件)'));
});

test('manifest schema validator and static anti-mutation gates reject simulated regressions', () => {
  const schema = loadManifestSchema();
  assert.deepEqual(
    validateManifest({ abi: 2, id: 'myapp', version: 1, data_version: 1, name: 'My App' }, { schema }),
    []
  );
  // Mutation 1: Illegal ABI or reserved ID or broken dependentRequired / kind: resources constraints
  assert.ok(classifyAndValidateDocJsonBlock({ abi: 9, id: 'myapp', version: 1, data_version: 1, name: 'My App' }, schema).length > 0);
  assert.ok(classifyAndValidateDocJsonBlock({ abi: 2, id: 'files', version: 1, data_version: 1, name: 'Files' }, schema).length > 0);
  assert.ok(classifyAndValidateDocJsonBlock({ abi: 2, id: 'myapp', version: 1, data_version: 1, name: 'My App', default_locale: 'zh_cn' }, schema).length > 0);
  assert.ok(classifyAndValidateDocJsonBlock({ abi: 2, id: 'fontpk', version: 1, data_version: 1, name: 'Fonts', kind: 'resources', file_volume: 'flash' }, schema).length > 0);
  assert.ok(classifyAndValidateDocJsonBlock({ abi: 2, id: 'fontpk', version: 1, data_version: 1, name: 'Fonts', kind: 'resources', lockscreen: true }, schema).length > 0);
  assert.ok(classifyAndValidateDocJsonBlock({ abi: 2, id: 'fontpk', version: 1, data_version: 1, name: 'Fonts', kind: 'resources', settings: true }, schema).length > 0);
  assert.deepEqual(classifyAndValidateDocJsonBlock({ abi: 2, id: 'fontpk', version: 1, data_version: 1, name: 'Fonts', kind: 'resources' }, schema), []);

  // Mutation 2: Missing / nonexistent C header include & wrong C function call arity
  const headers = buildCHeaderAllowlists();
  const cSymbols = buildCSymbolAllowlists(buildApiData());
  assert.doesNotThrow(() => verifyCSnippetIncludes('#include "platform/epd_app.h"\n#include "lvgl.h"', 'valid.md', false, headers));
  assert.throws(() => verifyCSnippetIncludes('#include "nonexistent_header.h"', 'mutated.md', false, headers));
  assert.throws(() => verifyCSnippetIncludes('#include "epd_reading_data.h"', 'public-app-guide.md', false, headers));
  assert.doesNotThrow(() => verifyCSnippetIncludes('#include "epd_reading_data.h"', 'component-readme.md', true, headers));
  assert.doesNotThrow(() => verifyCSnippetSymbols('storage_record_save(path, 0x1234u, 1u, &cfg, sizeof(cfg));', 'valid.md', false, cSymbols));
  assert.throws(() => verifyCSnippetSymbols('storage_record_save(path);', 'arity-mutant.md', false, cSymbols), /expected 5/);

  // Mutation 5: Equal-count symbol replacement in firmware baseline (missing public header API)
  const baseline = readFirmwareExportsBaseline();
  const equalCountMutant = baseline.exports.map((sym) => (sym === 'epd_app_status_begin' ? 'epd_zz_fake_replacement' : sym)).sort();
  assert.equal(equalCountMutant.length, baseline.exports.length);
  assert.throws(() => buildApiData({ targetExports: equalCountMutant }), /epd_app_status_begin/);

  // Mutation 3: Unsupported VitePress container (::: note) and Markdown table row mismatch
  assert.throws(() => extractAndVerifyContainers('::: note Title\nBody\n:::', 'mutated.md'));
  assert.deepEqual(extractAndVerifyContainers('::: info Title\nBody\n:::', 'valid.md'), ['info']);
  const tblZh = extractMarkdownTables('| A | B |\n| --- | --- |\n| 1 | 2 |\n| 3 | 4 |');
  const tblEnMissingRow = extractMarkdownTables('| A | B |\n| --- | --- |\n| 1 | 2 |');
  assert.notDeepEqual(tblZh, tblEnMissingRow);

  // Mutation 4: Non-AP private 192.168.x.x IP and forward-slash workstation path
  const matchesForbidden = (txt) => FORBIDDEN_PATTERNS.some(([re]) => re.test(txt));
  assert.equal(matchesForbidden('Connect to SoftAP http://192.168.169.1/'), false);
  assert.equal(matchesForbidden('Connect to router http://192.168.1.50/'), true);
  assert.equal(matchesForbidden('--board_search_path=D:/program/LV_EpdReder/boards'), true);
});

test('all authored zh/en Markdown mirrors, JSON blocks, C includes/symbols, and tables pass static gates', () => {
  const catalog = loadCatalog({ requireEn: true });
  const schema = loadManifestSchema();
  const apiData = buildApiData();
  const cHeaders = buildCHeaderAllowlists();
  const cSymbols = buildCSymbolAllowlists(apiData);

  for (const article of catalog.articles) {
    const isInternalOrComponent = Boolean(article.component) || article.section === 'architecture' || article.section === 'contributing';
    const shape = {};
    for (const locale of ['zh', 'en']) {
      const srcRel = locale === 'en' ? article.sourceEn : article.source;
      const raw = fs.readFileSync(path.join(repositoryRoot, srcRel), 'utf8').replace(/\r\n/g, '\n');
      const { body } = parseDocument(raw);
      for (const [pattern, reason] of FORBIDDEN_PATTERNS) {
        assert.ok(!pattern.test(body), `${srcRel}: ${reason}`);
      }
      const containers = extractAndVerifyContainers(body, srcRel);
      const headings = extractMarkdownHeadings(body);
      const tables = extractMarkdownTables(body);
      const blocks = extractFencedBlocks(body);
      if (locale === 'en') {
        for (const h of headings) {
          const stripped = h.text.replace(/`[^`]*`/g, '');
          assert.ok(!/\p{Script=Han}/u.test(stripped), `${srcRel}: untranslated Chinese heading: "${h.text}"`);
        }
      }
      for (const block of blocks) {
        const snippet = block.lines.join('\n').trim();
        if (block.lang === 'json' && snippet) {
          const parsed = JSON.parse(snippet);
          const errs = classifyAndValidateDocJsonBlock(parsed, schema);
          assert.equal(errs.length, 0, `${srcRel}:${block.startLine}: ${errs.join('; ')}`);
        } else if (block.lang === 'c' && snippet) {
          verifyCSnippetIncludes(snippet, `${srcRel}:${block.startLine}`, isInternalOrComponent, cHeaders);
          verifyCSnippetSymbols(snippet, `${srcRel}:${block.startLine}`, isInternalOrComponent, cSymbols);
        }
      }
      shape[locale] = {
        containers,
        headingLevels: headings.map((h) => h.level),
        tables,
        codeLangs: blocks.map((b) => b.lang)
      };
    }
    assert.deepEqual(shape.en.codeLangs, shape.zh.codeLangs, `${article.id}: code fence language sequence mismatch`);
    assert.deepEqual(shape.en.headingLevels, shape.zh.headingLevels, `${article.id}: Markdown heading hierarchy mismatch`);
    assert.deepEqual(shape.en.tables, shape.zh.tables, `${article.id}: Markdown table row/column parity mismatch`);
    assert.deepEqual(shape.en.containers, shape.zh.containers, `${article.id}: VitePress container sequence mismatch`);
  }

  for (const rel of collectSupplementalFiles()) {
    const full = path.join(repositoryRoot, rel);
    if (!fs.existsSync(full)) continue;
    const text = fs.readFileSync(full, 'utf8').replace(/\r\n/g, '\n');
    for (const [pattern, reason] of FORBIDDEN_PATTERNS) {
      assert.ok(!pattern.test(text), `${rel}: ${reason}`);
    }
    if (rel.endsWith('.md')) {
      const { body } = parseDocument(text);
      extractAndVerifyContainers(body, rel);
      const blocks = extractFencedBlocks(body);
      const isInternalOrModule = rel.startsWith('modules/') || rel.includes('managed_operation');
      for (const block of blocks) {
        const snippet = block.lines.join('\n').trim();
        if (block.lang === 'json' && snippet) {
          const errs = classifyAndValidateDocJsonBlock(JSON.parse(snippet), schema);
          assert.equal(errs.length, 0, `${rel}:${block.startLine}: ${errs.join('; ')}`);
        } else if (block.lang === 'c' && snippet) {
          verifyCSnippetIncludes(snippet, `${rel}:${block.startLine}`, isInternalOrModule, cHeaders);
          verifyCSnippetSymbols(snippet, `${rel}:${block.startLine}`, isInternalOrModule, cSymbols);
        }
      }
    }
  }
});
