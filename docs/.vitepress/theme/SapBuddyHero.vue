<script setup>
import { computed, onMounted, onUnmounted, ref } from 'vue';

const STATES = [
  { id: 'happy', duration: 4200, sproutTransform: '' },
  { id: 'reading', duration: 3400, sproutTransform: '' },
  { id: 'ai', duration: 3400, sproutTransform: 'translate(58 30) scale(1.05) translate(-58 -30)' },
  { id: 'sleep', duration: 3600, sproutTransform: 'rotate(13 58 30)' },
  { id: 'flash', duration: 3400, sproutTransform: 'translate(58 30) scale(1.07) translate(-58 -30)' },
  { id: 'lowbat', duration: 3200, sproutTransform: 'rotate(18 58 30)' }
];

const stateIndex = ref(0);
const flashing = ref(false);

const currentState = computed(() => STATES[stateIndex.value]);

let cycleTimer = null;
let swapTimer = null;
let settleTimer = null;

function clearTimers() {
  if (cycleTimer !== null) clearTimeout(cycleTimer);
  if (swapTimer !== null) clearTimeout(swapTimer);
  if (settleTimer !== null) clearTimeout(settleTimer);
  cycleTimer = null;
  swapTimer = null;
  settleTimer = null;
}

function scheduleNext(reducedMotion) {
  const delay = STATES[stateIndex.value].duration;
  cycleTimer = setTimeout(() => {
    if (reducedMotion) {
      stateIndex.value = (stateIndex.value + 1) % STATES.length;
      scheduleNext(true);
      return;
    }

    flashing.value = true;
    swapTimer = setTimeout(() => {
      stateIndex.value = (stateIndex.value + 1) % STATES.length;
    }, 70);
    settleTimer = setTimeout(() => {
      flashing.value = false;
      scheduleNext(false);
    }, 155);
  }, delay);
}

onMounted(() => {
  const reducedMotion =
    typeof window !== 'undefined' &&
    typeof window.matchMedia === 'function' &&
    window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  scheduleNext(reducedMotion);
});

onUnmounted(() => {
  clearTimers();
});
</script>

<template>
  <svg
    class="sap-buddy-hero"
    xmlns="http://www.w3.org/2000/svg"
    viewBox="25 7 71 103"
    aria-hidden="true"
  >
    <!-- .sap sprout -->
    <g class="sb-sprout" :transform="currentState.sproutTransform || undefined">
      <path d="M58 31 C58 23.5 59 19.5 61 16.5" fill="none" stroke="var(--sb-sprout, #0f6b5b)" stroke-width="4.4" stroke-linecap="round" />
      <path d="M59 20.5 C60 10 71 7 82 10 C80 20.5 69 25 59 20.5 Z" fill="var(--sb-sprout, #0f6b5b)" />
      <path d="M62.5 19.2 Q69.5 14.5 76 12.6" fill="none" stroke="var(--sb-vein, #f5f5f2)" stroke-width="2.1" stroke-linecap="round" />
      <path d="M58 22.8 C54 15.8 46.5 14.8 40 18 C43.5 24.5 51.5 26 58 22.8 Z" fill="var(--sb-sprout, #0f6b5b)" />
    </g>

    <!-- Physical KEY1 side ear & handheld chassis -->
    <rect x="86" y="45" width="7.5" height="17" rx="3.75" fill="var(--sb-chassis, #161616)" />
    <rect x="28" y="30" width="60" height="78" rx="11" fill="var(--sb-chassis, #161616)" />

    <!-- E-Ink screen region (flashes inverted on state switch) -->
    <g :class="['sb-screen', { 'is-flashing': flashing }]">
      <rect
        x="35"
        y="37"
        width="46"
        height="54"
        rx="5.5"
        fill="var(--sb-screen, #f5f5f2)"
        stroke="var(--sb-screen-stroke, transparent)"
        stroke-width="2.6"
      />

      <!-- 1. Happy default (animated blink) -->
      <g v-if="currentState.id === 'happy'">
        <rect class="sb-eye" x="43.5" y="55" width="5.5" height="9" rx="2.75" fill="var(--sb-ink, #161616)" />
        <rect class="sb-eye" x="67" y="55" width="5.5" height="9" rx="2.75" fill="var(--sb-ink, #161616)" />
        <path d="M52 67 Q58 72.8 64 67" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="3.4" stroke-linecap="round" />
      </g>

      <!-- 2. Reading (books) -->
      <g v-else-if="currentState.id === 'reading'">
        <rect x="39.5" y="48.5" width="15" height="12" rx="2.5" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="2.8" />
        <rect x="61.5" y="48.5" width="15" height="12" rx="2.5" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="2.8" />
        <line x1="54.5" y1="54" x2="61.5" y2="54" stroke="var(--sb-ink, #161616)" stroke-width="2.8" />
        <rect class="sb-read-pupil" x="45" y="53.5" width="4" height="4" rx="1" fill="var(--sb-ink, #161616)" />
        <rect class="sb-read-pupil" x="67" y="53.5" width="4" height="4" rx="1" fill="var(--sb-ink, #161616)" />
        <path d="M41 70 H75 M41 75.5 H69 M41 81 H58" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="2.5" stroke-linecap="round" />
      </g>

      <!-- 3. AI Voice -->
      <g v-else-if="currentState.id === 'ai'">
        <rect class="sb-eq sb-eq-1" x="41" y="58" width="4.5" height="13" rx="2" fill="var(--sb-ink, #161616)" />
        <rect class="sb-eq sb-eq-2" x="48.5" y="52" width="4.5" height="25" rx="2" fill="var(--sb-ink, #161616)" />
        <rect class="sb-eq sb-eq-3" x="56" y="48" width="4.5" height="33" rx="2" fill="var(--sb-accent, #0f6b5b)" />
        <rect class="sb-eq sb-eq-2" x="63.5" y="54" width="4.5" height="21" rx="2" fill="var(--sb-ink, #161616)" />
        <rect class="sb-eq sb-eq-1" x="71" y="59" width="4.5" height="11" rx="2" fill="var(--sb-ink, #161616)" />
        <path class="sb-spark" d="M74 42 L75.2 45 L78 46.2 L75.2 47.4 L74 50.4 L72.8 47.4 L70 46.2 L72.8 45 Z" fill="var(--sb-accent, #0f6b5b)" />
      </g>

      <!-- 4. Sleep Wallpaper -->
      <g v-else-if="currentState.id === 'sleep'">
        <path d="M41.5 60 Q46.5 65 51.5 60" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="3.2" stroke-linecap="round" />
        <path d="M64.5 60 Q69.5 65 74.5 60" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="3.2" stroke-linecap="round" />
        <circle cx="58" cy="69" r="2.2" fill="var(--sb-ink, #161616)" />
        <path class="sb-zzz sb-zzz-1" d="M67 43 H74 L67 50 H74" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round" />
        <path class="sb-zzz sb-zzz-2" d="M59 47 H63.5 L59 51.5 H63.5" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" />
      </g>

      <!-- 5. Installing .sap -->
      <g v-else-if="currentState.id === 'flash'">
        <rect x="44" y="49" width="5.5" height="6.5" rx="2" fill="var(--sb-ink, #161616)" />
        <rect x="66.5" y="49" width="5.5" height="6.5" rx="2" fill="var(--sb-ink, #161616)" />
        <rect x="40" y="64" width="36" height="11" rx="2.5" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="2.6" />
        <rect class="sb-prog sb-prog-1" x="43" y="67" width="6.2" height="5" rx="1" fill="var(--sb-accent, #0f6b5b)" />
        <rect class="sb-prog sb-prog-2" x="50.9" y="67" width="6.2" height="5" rx="1" fill="var(--sb-accent, #0f6b5b)" />
        <rect class="sb-prog sb-prog-3" x="58.8" y="67" width="6.2" height="5" rx="1" fill="var(--sb-accent, #0f6b5b)" />
        <rect class="sb-prog sb-prog-4" x="66.7" y="67" width="6.2" height="5" rx="1" fill="var(--sb-accent, #0f6b5b)" />
      </g>

      <!-- 6. Low Battery / Error -->
      <g v-else-if="currentState.id === 'lowbat'">
        <path d="M43 54 L50 61 M50 54 L43 61" stroke="var(--sb-ink, #161616)" stroke-width="3" stroke-linecap="round" />
        <path d="M66 54 L73 61 M73 54 L66 61" stroke="var(--sb-ink, #161616)" stroke-width="3" stroke-linecap="round" />
        <path d="M50 71 L54 68.5 L58 71 L62 68.5 L66 71" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round" />
        <g class="sb-lowbat-icon">
          <rect x="64" y="41.5" width="11" height="6" rx="1.2" fill="none" stroke="var(--sb-ink, #161616)" stroke-width="1.8" />
          <rect x="75.5" y="43.3" width="1.8" height="2.4" rx="0.6" fill="var(--sb-ink, #161616)" />
        </g>
      </g>
    </g>

    <!-- Subtle chin gesture pill -->
    <rect x="51" y="98.2" width="14" height="3" rx="1.5" fill="var(--sb-chin, #f5f5f2)" opacity="0.4" />
  </svg>
</template>

<style scoped>
.sap-buddy-hero {
  display: block;
  flex-shrink: 0;
  overflow: visible;
}

.sb-sprout {
  transition: transform 0.28s ease;
}

.sb-screen.is-flashing {
  filter: invert(1);
}

/* 1. Happy: natural blink + playful quick double-blink */
.sb-eye {
  transform-box: fill-box;
  transform-origin: center;
  animation: sb-blink 3.8s ease-in-out infinite;
}

@keyframes sb-blink {
  0%, 26%, 32%, 62%, 68%, 74%, 100% {
    transform: scaleY(1);
  }
  29%, 65%, 71% {
    transform: scaleY(0.12);
  }
}

/* 2. Reading: subtle left-to-right eye scan */
.sb-read-pupil {
  animation: sb-read-scan 2.4s steps(3, end) infinite;
}

@keyframes sb-read-scan {
  0% { transform: translateX(-1px); }
  50% { transform: translateX(1.8px); }
  100% { transform: translateX(-1px); }
}

/* 3. AI Voice: stepped e-ink equalizer */
.sb-eq {
  transform-box: fill-box;
  transform-origin: center;
}

.sb-eq-1 { animation: sb-eq-a 0.9s steps(3) infinite; }
.sb-eq-2 { animation: sb-eq-b 0.75s steps(3) infinite; }
.sb-eq-3 { animation: sb-eq-c 0.85s steps(3) infinite; }

@keyframes sb-eq-a {
  0%, 100% { transform: scaleY(0.55); }
  50% { transform: scaleY(1.05); }
}

@keyframes sb-eq-b {
  0%, 100% { transform: scaleY(1); }
  50% { transform: scaleY(0.45); }
}

@keyframes sb-eq-c {
  0%, 100% { transform: scaleY(0.7); }
  50% { transform: scaleY(1.08); }
}

.sb-spark {
  transform-box: fill-box;
  transform-origin: center;
  animation: sb-spark 1.2s steps(2) infinite;
}

@keyframes sb-spark {
  0%, 100% { transform: scale(1); opacity: 1; }
  50% { transform: scale(0.72); opacity: 0.55; }
}

/* 4. Sleep: drifting Zz */
.sb-zzz-1 {
  animation: sb-zzz 2.2s ease-in-out infinite;
}

.sb-zzz-2 {
  animation: sb-zzz 2.2s ease-in-out 0.6s infinite;
}

@keyframes sb-zzz {
  0%, 100% { transform: translate(0, 0); opacity: 0.95; }
  50% { transform: translate(1px, -2px); opacity: 0.4; }
}

/* 5. Installing .sap: stepped progress fill */
.sb-prog {
  opacity: 0;
  animation: sb-prog-fill 2.8s steps(1, end) infinite;
}

.sb-prog-1 { animation-delay: 0s; }
.sb-prog-2 { animation-delay: 0.55s; }
.sb-prog-3 { animation-delay: 1.1s; }
.sb-prog-4 { animation-delay: 1.65s; }

@keyframes sb-prog-fill {
  0% { opacity: 1; }
  88% { opacity: 1; }
  100% { opacity: 0; }
}

/* 6. Low battery blink */
.sb-lowbat-icon {
  animation: sb-bat-blink 1.1s steps(2, end) infinite;
}

@keyframes sb-bat-blink {
  0% { opacity: 1; }
  50% { opacity: 0.2; }
  100% { opacity: 1; }
}

@media (prefers-reduced-motion: reduce) {
  .sb-sprout {
    transition: none;
  }

  .sb-eye,
  .sb-read-pupil,
  .sb-eq,
  .sb-spark,
  .sb-zzz-1,
  .sb-zzz-2,
  .sb-prog,
  .sb-lowbat-icon {
    animation: none;
  }

  .sb-prog {
    opacity: 1;
  }
}
</style>
