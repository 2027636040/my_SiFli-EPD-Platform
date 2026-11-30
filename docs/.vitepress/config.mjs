import { defineConfig } from 'vitepress';
import path from 'node:path';
import { docsRoot, loadCatalog, repository, location, sourceMap, resolveLink, slugify } from '../scripts/catalog.mjs';
import { tokenize } from './search.mjs';

const catalog = loadCatalog();
const sources = sourceMap(catalog);
const site = location(process.env.DOCS_SITE_URL);
const articleFiles = new Map(catalog.articles.map((entry) => [entry.url.slice(1) + 'index.md', entry]));

function buildSectionSidebar(section) {
  const groups = section.groups.map((id) => {
    const group = catalog.groups.find((entry) => entry.id === id);
    const items = catalog.articles
      .filter((entry) => entry.group === id)
      .map((entry) => ({ text: entry.title, link: entry.url }));
    return {
      text: group.title,
      link: section.groups.length > 1 ? `/${section.id}/${group.id}/` : `/${section.id}/`,
      collapsed: false,
      items
    };
  });
  if (section.id === 'guides') {
    groups.push({
      text: '示例与模板',
      collapsed: false,
      items: [{ text: '示例与源码索引', link: '/guides/examples/' }]
    });
  }
  return groups;
}

const sidebar = Object.fromEntries(
  catalog.sections.map((section) => [`/${section.id}/`, buildSectionSidebar(section)])
);

const nav = catalog.sections.map((section) => ({
  text: section.title,
  link: `/${section.id}/`,
  activeMatch: `^/${section.id}/`
}));

function utf8TextHeadersPlugin() {
  const attach = (middlewares) => {
    middlewares.use((req, res, next) => {
      const pathname = (req.url || '').split('?')[0];
      if (/\.(?:txt|json|xml|md|svg)$/i.test(pathname)) {
        const origSetHeader = res.setHeader.bind(res);
        res.setHeader = (name, value) => {
          if (typeof name === 'string' && name.toLowerCase() === 'content-type' && typeof value === 'string' && !/charset=/i.test(value)) {
            return origSetHeader(name, `${value}; charset=utf-8`);
          }
          return origSetHeader(name, value);
        };
        const origWriteHead = res.writeHead.bind(res);
        res.writeHead = (statusCode, ...rest) => {
          const headers = rest[0] && typeof rest[0] === 'object'
            ? rest[0]
            : rest[1] && typeof rest[1] === 'object'
              ? rest[1]
              : null;
          if (headers) {
            for (const key of Object.keys(headers)) {
              if (key.toLowerCase() === 'content-type' && typeof headers[key] === 'string' && !/charset=/i.test(headers[key])) {
                headers[key] = `${headers[key]}; charset=utf-8`;
              }
            }
          }
          return origWriteHead(statusCode, ...rest);
        };
      }
      next();
    });
  };
  return {
    name: 'epd-utf8-text-headers',
    configureServer(server) { attach(server.middlewares); },
    configurePreviewServer(server) { attach(server.middlewares); }
  };
}

export default defineConfig({
  vite: {
    plugins: [utf8TextHeadersPlugin()]
  },
  lang: 'zh-CN',
  title: 'SiFli EPD Platform',
  description: 'SiFli SF32LB57 墨水屏动态应用与固件开发者文档',
  srcDir: '.generated',
  base: site.base,
  cleanUrls: false,
  sitemap: {
    hostname: site.origin,
    transformItems: (items) => items
      .filter((entry) => !entry.url.endsWith('404.html'))
      .map((entry) => ({ ...entry, url: site.base + entry.url.replace(/^\//, '') }))
  },
  head: [
    ['link', { rel: 'icon', type: 'image/svg+xml', href: site.base + 'assets/favicon.svg' }]
  ],
  themeConfig: {
    logo: {
      light: '/assets/logo-light.svg',
      dark: '/assets/logo-dark.svg',
      alt: 'SiFli EPD Platform'
    },
    siteTitle: 'SiFli EPD Platform',
    nav,
    sidebar,
    socialLinks: [{ icon: 'github', link: repository }],
    outline: { level: [2, 3], label: '本页目录' },
    docFooter: { prev: '上一篇', next: '下一篇' },
    notFound: {
      title: '页面不存在',
      quote: '该页面可能已迁移至新版文档路径，请通过顶部导航或站内搜索查找。',
      linkText: '返回文档首页',
      linkLabel: '返回文档首页'
    },
    editLink: {
      text: '在 GitHub 查看此页源码',
      pattern: (page) => page.frontmatter.sourcePath
        ? 'https://github.com/OpenSiFli/SiFli-EPD-Platform/blob/main/' + page.frontmatter.sourcePath
        : 'https://github.com/OpenSiFli/SiFli-EPD-Platform/tree/main/docs'
    },
    footer: {
      copyright: '© 2019–2026 SiFli Technologies(Nanjing) Co., Ltd',
      message: `<a href="${repository}/blob/main/LICENSE">Apache License 2.0</a> · <a href="${site.base}llms.txt">llms.txt</a> · <a href="${site.base}llms-full.txt">llms-full.txt</a> · <a href="${site.base}api-index.json">api-index.json</a> · <a href="${site.base}schema/app.schema.json">app.schema.json</a>`
    },
    search: {
      provider: 'local',
      options: {
        miniSearch: {
          options: { tokenize },
          searchOptions: { combineWith: 'AND', prefix: true, fuzzy: false }
        },
        _render(src, env, md) {
          // Compact high-density symbol index page before indexing to reduce client bundle size.
          let content = src;
          if (env.relativePath && env.relativePath.includes('reference/api-index/')) {
            content = content.replace(/ · /g, ' ');
          }
          return md.render(content, env);
        },
        translations: {
          button: { buttonText: '搜索文档', buttonAriaLabel: '搜索文档' },
          modal: {
            displayDetails: '显示详细结果',
            resetButtonTitle: '清除搜索',
            backButtonTitle: '关闭搜索',
            noResultsText: '没有找到相关文档',
            footer: { selectText: '选择', navigateText: '切换', closeText: '关闭' }
          }
        }
      }
    },
    returnToTopLabel: '返回顶部',
    sidebarMenuLabel: '文档目录',
    darkModeSwitchLabel: '外观',
    lightModeSwitchTitle: '切换浅色模式',
    darkModeSwitchTitle: '切换深色模式',
    skipToContentLabel: '跳至正文'
  },
  markdown: {
    codeCopyButtonTitle: '复制代码',
    anchor: { slugify },
    config(md) {
      const origTableOpen = md.renderer.rules.table_open || ((tokens, idx, options, env, self) => self.renderToken(tokens, idx, options));
      const origTableClose = md.renderer.rules.table_close || ((tokens, idx, options, env, self) => self.renderToken(tokens, idx, options));
      md.renderer.rules.table_open = (tokens, idx, options, env, self) =>
        '<div class="epd-table-scroll">' + origTableOpen(tokens, idx, options, env, self);
      md.renderer.rules.table_close = (tokens, idx, options, env, self) =>
        origTableClose(tokens, idx, options, env, self) + '</div>';

      md.core.ruler.after('inline', 'platform-source-links', (state) => {
        const file = state.env.relativePath || (state.env.path && path.relative(path.join(docsRoot, '.generated'), state.env.path).split(path.sep).join('/'));
        const article = articleFiles.get(file);
        if (!article) return;
        const visit = (tokens) => {
          for (const token of tokens) {
            const attribute = token.type === 'link_open' ? 'href' : token.type === 'image' ? 'src' : null;
            if (attribute) token.attrSet(attribute, resolveLink(token.attrGet(attribute), article.source, sources));
            if (token.children) visit(token.children);
          }
        };
        visit(state.tokens);
      });
    }
  }
});
