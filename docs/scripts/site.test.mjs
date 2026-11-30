import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { parse } from 'yaml';
import MiniSearch from 'minisearch';
import { loadCatalog, location, sourceMap, resolveLink, urlFor, slugify, repositoryRoot, docsRoot } from './catalog.mjs';
import { INCLUDE_TREES, EXTRA_HEADERS, EXCLUDED_HEADER_NAMES, buildApiData, renderApiIndexMarkdown } from './gen-api-index.mjs';
import { rewriteMarkdownLinks, extractMarkdownLinks } from './prepare.mjs';
import { tokenize } from '../.vitepress/search.mjs';

test('publication base matches the COS directory', () => {
  const workflow = parse(fs.readFileSync(path.join(repositoryRoot, '.github/workflows/deploy-docs.yml'), 'utf8'));
  const publisher = workflow.jobs.publish.steps.find((step) => step.uses === 'OpenSiFli/SiFliMirrorSync@v1');
  assert.equal(location(workflow.env.DOCS_SITE_URL).base, publisher.with.prefix);
  for (const invalid of ['http://example.com/', 'https://name:secret@example.com/docs/', 'https://example.com/docs?q=1',
    'https://example.com/docs#part', 'https://example.com/a//b', 'https://example.com/a%2fb']) {
    assert.throws(() => location(invalid));
  }
});

test('all authored documents and component READMEs have unique routes and non-empty groups', () => {
  const catalog = loadCatalog();
  assert.ok(catalog.articles.length >= 40, 'Expected substantial authored catalog');
  assert.equal(catalog.articles.filter((entry) => entry.component).length, catalog.components.length);
  assert.equal(new Set(catalog.articles.map((entry) => entry.url)).size, catalog.articles.length);
  for (const group of catalog.groups) {
    assert.ok(group.documents.length > 0, `Empty group: ${group.id}`);
  }
  assert.equal(urlFor('getting-started/quick-start.md', 'getting-started'), '/getting-started/quick-start/');
  assert.equal(urlFor('user/user-guide.md', 'getting-started'), '/getting-started/user/user-guide/');
  assert.equal(urlFor('development/first-application.md', 'guides'), '/guides/development/first-application/');
  assert.equal(urlFor('components/font/README.md', 'architecture'), '/architecture/components/font/');
});

test('source-relative links resolve from their original source directories', () => {
  const sources = sourceMap(loadCatalog());
  assert.equal(resolveLink('../architecture/architecture.md#双核', 'docs/content/user/user-guide.md', sources), '/architecture/architecture/#双核');
  assert.equal(resolveLink('include/font_wire.h', 'components/compute_reader_font/README.md', sources),
    'https://github.com/OpenSiFli/SiFli-EPD-Platform/blob/main/components/compute_reader_font/include/font_wire.h');
  assert.equal(resolveLink('../../public/assets/system-architecture.svg', 'docs/content/architecture/architecture.md', sources), '/assets/system-architecture.svg');
  assert.throws(() => resolveLink('./missing.md', 'docs/content/user/user-guide.md', sources));
  assert.equal(slugify('开关机、锁屏和返回'), '开关机锁屏和返回');
});

test('Chinese phrases and C identifier sub-tokens are searchable in the browser', () => {
  const browserTokenize = new Function(`return (${tokenize.toString()})`)();
  const options = { fields: ['text'], tokenize: browserTokenize };
  const index = new MiniSearch(options);
  index.addAll([
    { id: 'font', text: '阅读字体的字形缓存由 ACPU 处理。' },
    { id: 'api', text: '应用接口 epd_app_request_full_refresh' }
  ]);
  const client = MiniSearch.loadJSON(JSON.stringify(index), options);
  assert.equal(client.search('字形缓存', { combineWith: 'AND' })[0].id, 'font');
  assert.equal(client.search('epd_app_request_full_refresh', { combineWith: 'AND' })[0].id, 'api');
  assert.equal(client.search('full_refresh', { combineWith: 'AND' })[0].id, 'api');
  assert.equal(client.search('request_full_refresh', { combineWith: 'AND' })[0].id, 'api');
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
  for (const m of exclBlock[1].matchAll(/'([^']+)'/g)) {
    assert.ok(EXCLUDED_HEADER_NAMES.has(m[1]), `gen-api-index missing excluded header ${m[1]}`);
  }
});

test('preview server sets explicit UTF-8 charset on all text and data MIME types', () => {
  const previewSrc = fs.readFileSync(path.join(docsRoot, 'scripts/preview.mjs'), 'utf8');
  for (const ext of ['.html', '.txt', '.md', '.json', '.xml', '.js', '.mjs', '.css', '.svg']) {
    const escaped = ext.replace('.', '\\.');
    assert.match(previewSrc, new RegExp(`'${escaped}'\\s*:\\s*'[^']+charset=utf-8'`),
      `preview.mjs missing charset=utf-8 for ${ext}`);
  }
});

test('committed api-index.md stays synchronized with gen-api-index.mjs before prepare runs', () => {
  const expected = renderApiIndexMarkdown(buildApiData());
  const actual = fs.readFileSync(path.join(docsRoot, 'content/reference/api-index.md'), 'utf8').replace(/\r\n/g, '\n');
  assert.equal(actual, expected, 'docs/content/reference/api-index.md drifted from gen-api-index.mjs; run node scripts/gen-api-index.mjs');
});

test('markdown link rewriter canonicalizes llms-full.txt links without modifying code spans or fences', () => {
  const catalog = loadCatalog();
  const sources = sourceMap(catalog);
  const site = location('https://docs.sifli.com/projects/epd-platform/');
  const sample = [
    '详见 [SAP 格式](../reference/sap-format.md#stage-b)、[`epd_dev.py`](../../../tools/epd_dev.py)、[API JSON](/api-index.json) 与 [本节](#前置条件)。',
    '内联代码 `[fake](not-a-link.md)` 不应被改写。',
    '```markdown',
    '[fence-link](also-untouched.md)',
    '```'
  ].join('\n');
  const rewritten = rewriteMarkdownLinks(sample, 'docs/content/getting-started/quick-start.md', '/getting-started/quick-start/', sources, site);
  assert.ok(rewritten.includes('[SAP 格式](https://docs.sifli.com/projects/epd-platform/reference/sap-format/#stage-b)'));
  assert.ok(rewritten.includes('[`epd_dev.py`](https://github.com/OpenSiFli/SiFli-EPD-Platform/blob/main/tools/epd_dev.py)'));
  assert.ok(rewritten.includes('[API JSON](https://docs.sifli.com/projects/epd-platform/api-index.json)'));
  assert.ok(rewritten.includes('[本节](https://docs.sifli.com/projects/epd-platform/getting-started/quick-start/#前置条件)'));
  assert.ok(rewritten.includes('`[fake](not-a-link.md)`'));
  assert.ok(rewritten.includes('[fence-link](also-untouched.md)'));
  const extracted = extractMarkdownLinks(rewritten);
  assert.equal(extracted.length, 4);
  assert.ok(extracted.every((item) => item.href.startsWith('https://')));
});
