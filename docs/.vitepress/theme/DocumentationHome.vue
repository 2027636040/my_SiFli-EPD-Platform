<script setup>
import { computed, onUnmounted, ref } from 'vue';
import { useData, withBase } from 'vitepress';
import SapBuddyHero from './SapBuddyHero.vue';

const { frontmatter, lang } = useData();

const isEn = computed(() => (lang.value || '').toLowerCase().startsWith('en'));

const ui = computed(() => (isEn.value
  ? {
      specAria: 'Hardware and runtime baseline',
      actionsAria: 'Quick start actions',
      terminalAria: 'Three-step standalone app build commands',
      copyBtn: 'Copy',
      copiedBtn: 'Copied',
      copyAria: 'Copy three-step build commands',
      copiedAria: 'Commands copied',
      c1: '# 1. Initialize a dynamic app from template',
      c2: '# 2. Compile .so, verify imports, and pack .sap',
      c3: '# 3. Push and hot-install via device Web Portal',
      statExports: 'Firmware Exports',
      statHeaders: 'Public Headers',
      statPreflight: 'Stage B Preflight',
      journeysEyebrow: 'Choose Your Track',
      journeysTitle: 'Get Started by Role',
      sectionsEyebrow: 'Complete Technical Reference',
      sectionsTitle: 'Documentation Pillars'
    }
  : {
      specAria: '硬件与运行时基线',
      actionsAria: '快速开始',
      terminalAria: '独立应用构建三步命令',
      copyBtn: '复制命令',
      copiedBtn: '已复制',
      copyAria: '复制三步构建命令',
      copiedAria: '已复制命令',
      c1: '# 1. 初始化动态应用模板',
      c2: '# 2. 编译 .so、核验导入符号并打包 .sap',
      c3: '# 3. 通过设备 Portal 推送并热装到真机',
      statExports: '固件导出符号',
      statHeaders: '公开平台头',
      statPreflight: 'Stage B 预检',
      journeysEyebrow: '快速定位路径',
      journeysTitle: '按角色快速进入',
      sectionsEyebrow: '完整技术手册',
      sectionsTitle: '文档体系导航'
    }));

const HERO_COMMANDS = [
  'python tools/epd_dev.py init myai --template ai --dir ./myai',
  'python tools/epd_dev.py build --dir ./myai --compile-commands',
  'python tools/epd_dev.py push myai/output/myai.sap `',
  '    --host 192.168.169.1 --volume sd --user admin'
].join('\n');

const copied = ref(false);
let copyTimer = null;

const copyHeroCommands = async () => {
  try {
    if (navigator?.clipboard?.writeText) {
      await navigator.clipboard.writeText(HERO_COMMANDS);
    } else if (typeof document !== 'undefined') {
      const ta = document.createElement('textarea');
      ta.value = HERO_COMMANDS;
      ta.style.position = 'fixed';
      ta.style.opacity = '0';
      document.body.appendChild(ta);
      ta.select();
      document.execCommand('copy');
      document.body.removeChild(ta);
    }
    copied.value = true;
    if (copyTimer !== null) clearTimeout(copyTimer);
    copyTimer = setTimeout(() => {
      copied.value = false;
      copyTimer = null;
    }, 1800);
  } catch {
    // ignore clipboard permission errors
  }
};

onUnmounted(() => {
  if (copyTimer !== null) clearTimeout(copyTimer);
});

const titleLines = computed(() => {
  if (Array.isArray(frontmatter.value.hero?.titleLines) && frontmatter.value.hero.titleLines.length) {
    return frontmatter.value.hero.titleLines;
  }
  const raw = (frontmatter.value.hero?.name || 'SiFli EPD Platform 开发者文档').trim();
  const splitAt = raw.lastIndexOf(' ');
  return splitAt > 0 ? [raw.slice(0, splitAt), raw.slice(splitAt + 1)] : [raw];
});

const journeyTones = ['tone-teal', 'tone-blue', 'tone-indigo', 'tone-amber'];
const sectionIcons = ['rocket', 'layers', 'code', 'cpu', 'wrench', 'package'];
</script>

<template>
  <div class="home-shell">
    <!-- Band 1: Full-bleed dark hero inspired by Android Developers -->
    <section class="home-hero-band" aria-labelledby="documentation-title">
      <div class="home-inner hero-grid">
        <div class="hero-copy">
          <div class="hero-spec-strip" :aria-label="ui.specAria">
            <span class="spec-item">SF32LB57</span>
            <span class="spec-sep" aria-hidden="true">/</span>
            <span class="spec-item">RT-Thread</span>
            <span class="spec-sep" aria-hidden="true">/</span>
            <span class="spec-item">LVGL 9</span>
            <span class="spec-sep" aria-hidden="true">/</span>
            <span class="spec-item spec-item-em">ABI v2</span>
          </div>
          <div class="hero-title-row">
            <h1 id="documentation-title" class="hero-title">
              <span v-for="(line, idx) in titleLines" :key="idx" class="hero-title-line">
                {{ line }}<template v-if="idx < titleLines.length - 1">&nbsp;</template>
              </span>
            </h1>
            <SapBuddyHero class="hero-buddy" />
          </div>
          <p class="intro-tagline">{{ frontmatter.hero.tagline }}</p>
          <nav class="documentation-actions" :aria-label="ui.actionsAria">
            <a
              v-for="action in frontmatter.hero.actions"
              :key="action.link"
              :class="['documentation-action', action.theme]"
              :href="withBase(action.link)"
            >
              {{ action.text }}
            </a>
          </nav>
        </div>

        <aside class="hero-terminal" :aria-label="ui.terminalAria">
          <div class="terminal-bar">
            <span class="terminal-dots" aria-hidden="true"><i></i><i></i><i></i></span>
            <span class="terminal-title">epd-app-sdk · PowerShell</span>
            <button
              type="button"
              class="terminal-copy-btn"
              :aria-label="copied ? ui.copiedAria : ui.copyAria"
              @click="copyHeroCommands"
            >
              {{ copied ? ui.copiedBtn : ui.copyBtn }}
            </button>
          </div>
          <pre class="terminal-code"><code><span class="t-comment">{{ ui.c1 }}</span>
<span class="t-cmd">python tools/epd_dev.py init myai --template ai --dir ./myai</span>

<span class="t-comment">{{ ui.c2 }}</span>
<span class="t-cmd">python tools/epd_dev.py build --dir ./myai --compile-commands</span>

<span class="t-comment">{{ ui.c3 }}</span>
<span class="t-cmd">python tools/epd_dev.py push myai/output/myai.sap `</span>
    --host 192.168.169.1 --volume sd --user admin</code></pre>
          <div class="terminal-stats">
            <span v-if="frontmatter.stats?.firmwareExports"><strong>{{ frontmatter.stats.firmwareExports }}</strong> {{ ui.statExports }}</span>
            <span v-if="frontmatter.stats?.publicHeaders"><strong>{{ frontmatter.stats.publicHeaders }}</strong> {{ ui.statHeaders }}</span>
            <span><strong>ABI v2</strong> {{ ui.statPreflight }}</span>
          </div>
        </aside>
      </div>
    </section>

    <!-- Band 2: White surface — Role-based quick entry -->
    <section v-if="frontmatter.journeys" class="home-band band-surface" aria-labelledby="journeys-title">
      <div class="home-inner">
        <div class="band-header">
          <span class="band-eyebrow">{{ ui.journeysEyebrow }}</span>
          <h2 id="journeys-title">{{ ui.journeysTitle }}</h2>
        </div>
        <div class="card-grid four">
          <a
            v-for="(item, idx) in frontmatter.journeys"
            :key="item.link"
            :class="['doc-card journey-card', journeyTones[idx % journeyTones.length]]"
            :href="withBase(item.link)"
          >
            <span class="card-badge">{{ item.badge }}</span>
            <h3>{{ item.title }}</h3>
            <p>{{ item.description }}</p>
            <span class="card-cta">
              <span>{{ item.cta }}</span>
              <span class="cta-arrow" aria-hidden="true">→</span>
            </span>
          </a>
        </div>
      </div>
    </section>

    <!-- Band 3: Soft tinted surface — 6 documentation pillars -->
    <section v-if="frontmatter.sections" class="home-band band-alt" aria-labelledby="sections-title">
      <div class="home-inner">
        <div class="band-header">
          <span class="band-eyebrow">{{ ui.sectionsEyebrow }}</span>
          <h2 id="sections-title">{{ ui.sectionsTitle }}</h2>
        </div>
        <div class="card-grid three">
          <div v-for="(sec, idx) in frontmatter.sections" :key="sec.link" class="doc-card static-card">
            <div class="section-card-head">
              <span class="section-icon" aria-hidden="true">
                <svg v-if="sectionIcons[idx % 6] === 'rocket'" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><path d="M4.5 16.5c-1.5 1.26-2 5-2 5s3.74-.5 5-2c.71-.84.7-2.13-.09-2.91a2.18 2.18 0 0 0-2.91-.09z"/><path d="M12 15l-3-3a22 22 0 0 1 2-3.95A12.88 12.88 0 0 1 22 2c0 2.72-.78 7.5-6 11a22.35 22.35 0 0 1-4 2z"/><path d="M9 12H4s.55-3.03 2-4c1.62-1.08 5 0 5 0"/><path d="M12 15v5s3.03-.55 4-2c1.08-1.62 0-5 0-5"/></svg>
                <svg v-else-if="sectionIcons[idx % 6] === 'layers'" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><polygon points="12 2 2 7 12 12 22 7 12 2"/><polyline points="2 17 12 22 22 17"/><polyline points="2 12 12 17 22 12"/></svg>
                <svg v-else-if="sectionIcons[idx % 6] === 'code'" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><polyline points="16 18 22 12 16 6"/><polyline points="8 6 2 12 8 18"/></svg>
                <svg v-else-if="sectionIcons[idx % 6] === 'cpu'" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><rect x="4" y="4" width="16" height="16" rx="2"/><rect x="9" y="9" width="6" height="6"/><path d="M9 1v3M15 1v3M9 20v3M15 20v3M20 9h3M20 14h3M1 9h3M1 14h3"/></svg>
                <svg v-else-if="sectionIcons[idx % 6] === 'wrench'" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><path d="M14.7 6.3a1 1 0 0 0 0 1.4l1.6 1.6a1 1 0 0 0 1.4 0l3.77-3.77a6 6 0 0 1-7.94 7.94l-6.91 6.91a2.12 2.12 0 0 1-3-3l6.91-6.91a6 6 0 0 1 7.94-7.94l-3.76 3.76z"/></svg>
                <svg v-else width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><path d="M21 16V8a2 2 0 0 0-1-1.73l-7-4a2 2 0 0 0-2 0l-7 4A2 2 0 0 0 3 8v8a2 2 0 0 0 1 1.73l7 4a2 2 0 0 0 2 0l7-4A2 2 0 0 0 21 16z"/><polyline points="3.27 6.96 12 12.01 20.73 6.96"/><line x1="12" y1="22.08" x2="12" y2="12"/></svg>
              </span>
              <h3><a :href="withBase(sec.link)">{{ sec.title }}</a></h3>
            </div>
            <p>{{ sec.description }}</p>
            <ul v-if="sec.links" class="card-links">
              <li v-for="sub in sec.links" :key="sub.link">
                <a :href="withBase(sub.link)">{{ sub.text }}</a>
              </li>
            </ul>
          </div>
        </div>
      </div>
    </section>
  </div>
</template>
