<script setup>
import { computed, nextTick, onMounted, onUnmounted, ref, watch } from 'vue';
import { useData, useRoute, withBase } from 'vitepress';
import DefaultTheme from 'vitepress/theme';

const { Layout } = DefaultTheme;
const { frontmatter, theme, lang } = useData();
const route = useRoute();

const repository = 'https://github.com/OpenSiFli/SiFli-EPD-Platform';
const STORAGE_KEY = 'epd-docs-sidebar-collapsed';

const isEn = computed(() => (lang.value || '').toLowerCase().startsWith('en'));
const homeHref = computed(() => (isEn.value ? '/en/' : '/'));

const ui = computed(() => (isEn.value
  ? {
      home: 'Docs Home',
      collapseSidebar: 'Collapse sidebar',
      expandSidebar: 'Expand sidebar',
      filterPlaceholder: 'Filter sidebar…',
      filterAria: 'Filter sidebar navigation',
      clearFilterAria: 'Clear sidebar filter',
      breadcrumbAria: 'Breadcrumb',
      machineAria: 'Machine-readable indexes',
      backToTop: 'Back to top',
      llmsTxt: '/en/llms.txt',
      llmsFullTxt: '/en/llms-full.txt'
    }
  : {
      home: '文档首页',
      collapseSidebar: '收起侧边导航栏',
      expandSidebar: '展开侧边导航栏',
      filterPlaceholder: '过滤目录…',
      filterAria: '过滤侧边栏目录',
      clearFilterAria: '清除过滤条件',
      breadcrumbAria: '当前位置',
      machineAria: '机器可读索引',
      backToTop: '返回顶部',
      llmsTxt: '/llms.txt',
      llmsFullTxt: '/llms-full.txt'
    }));

const navSection = computed(() => {
  const prefix = isEn.value ? '/en' : '';
  return theme.value.nav?.find((entry) => entry.link === `${prefix}/${frontmatter.value.section}/`);
});

const showTop = ref(false);
const sidebarCollapsed = ref(false);
const filterQuery = ref('');
const hasSidebarLayout = ref(false);

const syncSidebarFlag = () => {
  if (typeof document === 'undefined') return;
  hasSidebarLayout.value = Boolean(document.querySelector('.VPSidebar'));
};

let animateTimer = null;

const applySidebarState = (collapsed, animate = false) => {
  sidebarCollapsed.value = collapsed;
  if (typeof document !== 'undefined') {
    const root = document.documentElement;
    if (animate) {
      root.classList.add('epd-sidebar-animating');
      if (animateTimer !== null) clearTimeout(animateTimer);
      animateTimer = setTimeout(() => {
        root.classList.remove('epd-sidebar-animating');
        animateTimer = null;
      }, 250);
    }
    root.classList.toggle('epd-sidebar-collapsed', collapsed);
  }
  if (typeof localStorage !== 'undefined') {
    try {
      localStorage.setItem(STORAGE_KEY, collapsed ? '1' : '0');
    } catch {
      // ignore storage quota / privacy mode errors
    }
  }
};

const toggleSidebar = () => {
  applySidebarState(!sidebarCollapsed.value, true);
};

const applySidebarFilter = () => {
  if (typeof document === 'undefined') return;
  const nav = document.getElementById('VPSidebarNav');
  if (!nav) return;
  const q = filterQuery.value.trim().toLowerCase();
  const groups = nav.querySelectorAll('.group');
  for (const group of groups) {
    const items = group.querySelectorAll('.VPSidebarItem:not(.level-0)');
    if (!q) {
      group.classList.remove('epd-filter-hidden');
      for (const item of items) item.classList.remove('epd-filter-hidden');
      continue;
    }
    let matchedInGroup = 0;
    for (const item of items) {
      const text = (item.textContent || '').toLowerCase();
      const matched = text.includes(q);
      item.classList.toggle('epd-filter-hidden', !matched);
      if (matched) matchedInGroup++;
    }
    const groupTitle = (group.querySelector('.level-0 > .item')?.textContent || '').toLowerCase();
    if (matchedInGroup === 0 && groupTitle.includes(q)) {
      for (const item of items) item.classList.remove('epd-filter-hidden');
      matchedInGroup = items.length || 1;
    }
    group.classList.toggle('epd-filter-hidden', matchedInGroup === 0);
  }
};

const clearFilter = () => {
  filterQuery.value = '';
};

const onScroll = () => {
  showTop.value = window.scrollY > 420;
};

watch(filterQuery, () => {
  nextTick(applySidebarFilter);
});

watch(
  () => route.path,
  () => {
    filterQuery.value = '';
    nextTick(() => {
      syncSidebarFlag();
      applySidebarFilter();
    });
  }
);

const onResize = () => {
  syncSidebarFlag();
  if (typeof document === 'undefined') return;
  if (animateTimer === null) {
    document.documentElement.classList.remove('epd-sidebar-animating');
  }
  let closedOverlay = false;
  if (window.innerWidth >= 960 && document.querySelector('.VPSidebar.open')) {
    const backdrop = document.querySelector('.Layout > .VPBackdrop');
    if (backdrop instanceof HTMLElement) backdrop.click();
    else window.dispatchEvent(new KeyboardEvent('keyup', { key: 'Escape' }));
    closedOverlay = true;
  }
  if (window.innerWidth >= 768 && document.querySelector('.VPNavBar.screen-open')) {
    const burger = document.querySelector('.VPNavBarHamburger.active');
    if (burger instanceof HTMLElement) burger.click();
    closedOverlay = true;
  }
  if (closedOverlay) {
    nextTick(() => {
      if (!document.querySelector('.VPSidebar.open, .VPNavBar.screen-open, .VPLocalSearchBox')) {
        document.body.style.removeProperty('overflow');
      }
    });
  }
};

onMounted(() => {
  onScroll();
  window.addEventListener('scroll', onScroll, { passive: true });
  window.addEventListener('resize', onResize, { passive: true });
  syncSidebarFlag();
  try {
    if (localStorage.getItem(STORAGE_KEY) === '1') {
      applySidebarState(true);
    }
  } catch {
    // ignore storage errors
  }
});

onUnmounted(() => {
  window.removeEventListener('scroll', onScroll);
  window.removeEventListener('resize', onResize);
  if (animateTimer !== null) {
    clearTimeout(animateTimer);
    animateTimer = null;
  }
});

const scrollTop = () => {
  window.scrollTo({ top: 0, behavior: 'smooth' });
};
</script>

<template>
  <Layout>
    <template #nav-bar-title-after>
      <span class="documentation-badge">ABI v2</span>
    </template>

    <template #sidebar-nav-before>
      <div class="sidebar-toolbar">
        <div class="sidebar-toolbar-row">
          <a class="sidebar-home" :href="withBase(homeHref)">
            <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">
              <path d="M19 12H5M12 19l-7-7 7-7" />
            </svg>
            <span>{{ ui.home }}</span>
          </a>
          <button
            type="button"
            class="sidebar-collapse-btn"
            :title="ui.collapseSidebar"
            :aria-label="ui.collapseSidebar"
            @click="toggleSidebar"
          >
            <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">
              <path d="M15 18l-6-6 6-6" />
            </svg>
          </button>
        </div>
        <div class="sidebar-filter">
          <svg class="sidebar-filter-icon" width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">
            <path d="M3 6h18M7 12h10M10 18h4" />
          </svg>
          <input
            v-model="filterQuery"
            type="text"
            inputmode="search"
            class="sidebar-filter-input"
            :placeholder="ui.filterPlaceholder"
            :aria-label="ui.filterAria"
          />
          <button
            v-if="filterQuery"
            type="button"
            class="sidebar-filter-clear"
            :aria-label="ui.clearFilterAria"
            @click="clearFilter"
          >
            ×
          </button>
        </div>
      </div>
    </template>

    <template #doc-before>
      <nav v-if="navSection" class="document-breadcrumb" :aria-label="ui.breadcrumbAria">
        <a :href="withBase(homeHref)">{{ ui.home }}</a>
        <span class="crumb-sep" aria-hidden="true">›</span>
        <a :href="withBase(navSection.link)">{{ navSection.text }}</a>
        <template v-if="frontmatter.groupTitle && frontmatter.sourcePath">
          <span class="crumb-sep" aria-hidden="true">›</span>
          <span>{{ frontmatter.groupTitle }}</span>
        </template>
        <template v-if="frontmatter.sourcePath">
          <span class="crumb-sep" aria-hidden="true">›</span>
          <span class="current">{{ frontmatter.title }}</span>
        </template>
        <template v-else-if="frontmatter.title && frontmatter.title !== navSection.text">
          <span class="crumb-sep" aria-hidden="true">›</span>
          <span class="current">{{ frontmatter.title }}</span>
        </template>
      </nav>
    </template>

    <template #aside-top>
      <div class="documentation-repository">
        <a :href="repository" target="_blank" rel="noreferrer">
          <svg class="repository-icon" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" aria-hidden="true">
            <path d="M5 3h14v18H6a3 3 0 0 1 0-6h13M5 3v12M8 7h7M8 10h5" />
          </svg>
          <span class="repo-meta"><small>OpenSiFli</small><strong>SiFli-EPD-Platform</strong></span>
          <span class="repo-ext" aria-hidden="true">↗</span>
        </a>
      </div>
      <div class="documentation-machine-links" :aria-label="ui.machineAria">
        <a :href="withBase(ui.llmsTxt)">llms.txt</a>
        <a :href="withBase(ui.llmsFullTxt)">llms-full.txt</a>
        <a :href="withBase('/api-index.json')">api-index.json</a>
        <a :href="withBase('/schema/app.schema.json')">schema</a>
      </div>
    </template>

    <template #layout-bottom>
      <button
        v-show="sidebarCollapsed && hasSidebarLayout"
        type="button"
        class="sidebar-expand-fab"
        :title="ui.expandSidebar"
        :aria-label="ui.expandSidebar"
        @click="toggleSidebar"
      >
        <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">
          <path d="M9 18l6-6-6-6" />
        </svg>
      </button>
      <button
        v-show="showTop"
        type="button"
        class="back-to-top"
        :title="ui.backToTop"
        :aria-label="ui.backToTop"
        @click="scrollTop"
      >
        <svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">
          <path d="M18 15l-6-6-6 6" />
        </svg>
      </button>
    </template>
  </Layout>
</template>
