<script lang="ts" setup>
/*
 * Ringanzeige: Bogen von min bis max (270°), Ist-Wert als gefüllter Bogen, Sollwert als Marke.
 * Bei fehlendem Messwert oder veralteten Daten wird der Ring grau.
 */
import { computed } from "vue";

const props = defineProps<{
  temp: number | null;
  target: number | null;
  unit: string;
  min: number;
  max: number;
  stale?: boolean;
  heating?: boolean;
  // Beschriftung für Screenreader (inkl. Sollwert); ohne Angabe nur Ist-Wert
  ariaLabel?: string;
}>();

const R = 84;
const C = 2 * Math.PI * R;
const SWEEP = 0.75; // 270°

const frac = (v: number) => Math.max(0, Math.min(1, (v - props.min) / (props.max - props.min)));

const tempDash = computed(() => {
  if (props.temp == null) {
    return `0 ${C}`;
  }
  const len = frac(props.temp) * SWEEP * C;
  return `${len} ${C}`;
});

// Sollwert-Marke: Winkel ab Start (135°)
const targetPos = computed(() => {
  if (props.target == null || props.target <= 0) {
    return null;
  }
  const a = ((135 + frac(props.target) * 270) * Math.PI) / 180;
  return { x1: 100 + (R - 13) * Math.cos(a), y1: 100 + (R - 13) * Math.sin(a), x2: 100 + (R + 13) * Math.cos(a), y2: 100 + (R + 13) * Math.sin(a) };
});

const tempText = computed(() => (props.temp == null ? "–" : props.temp.toFixed(1)));
</script>

<template>
  <div class="gauge" :class="{ stale: stale || temp == null }">
    <svg viewBox="0 0 200 200" role="img" :aria-label="ariaLabel ?? `${tempText} ${unit}`">
      <defs>
        <linearGradient id="heatGrad" x1="0" y1="1" x2="1" y2="0">
          <stop offset="0%" stop-color="#38BDF8" />
          <stop offset="45%" stop-color="#F5A524" />
          <stop offset="100%" stop-color="#EF4444" />
        </linearGradient>
      </defs>
      <!-- Hintergrundbogen -->
      <circle cx="100" cy="100" :r="R" class="track" :stroke-dasharray="`${SWEEP * C} ${C}`" transform="rotate(135 100 100)" />
      <!-- Ist-Wert -->
      <circle v-if="temp != null" cx="100" cy="100" :r="R" class="value" :stroke-dasharray="tempDash" transform="rotate(135 100 100)" />
      <!-- Sollwert -->
      <line v-if="targetPos" v-bind="targetPos" class="target" />
    </svg>
    <div class="center">
      <div class="temp tabular">
        {{ tempText }}<span class="unit">{{ unit }}</span>
      </div>
      <slot />
    </div>
  </div>
</template>

<style scoped>
.gauge {
  position: relative;
  width: 100%;
  max-width: 280px;
  aspect-ratio: 1;
  margin: 0 auto;
}
svg {
  width: 100%;
  height: 100%;
}
circle {
  fill: none;
  stroke-width: 14;
  stroke-linecap: round;
}
.track {
  stroke: rgba(var(--v-theme-on-surface), 0.08);
}
.value {
  stroke: url(#heatGrad);
  transition: stroke-dasharray 0.8s ease;
}
.target {
  stroke: rgb(var(--v-theme-target));
  stroke-width: 5;
  stroke-linecap: round;
}
.stale .value {
  stroke: rgba(var(--v-theme-on-surface), 0.25);
}
.stale .temp {
  opacity: 0.45;
}
.center {
  position: absolute;
  inset: 0;
  display: flex;
  flex-direction: column;
  align-items: center;
  justify-content: center;
  text-align: center;
  padding-top: 6%;
}
.temp {
  font-size: clamp(2.6rem, 9vw, 3.6rem);
  font-weight: 700;
  line-height: 1;
  letter-spacing: -0.03em;
}
.unit {
  font-size: 0.4em;
  font-weight: 600;
  margin-left: 2px;
  opacity: 0.7;
  vertical-align: super;
}
@media (prefers-reduced-motion: reduce) {
  .value {
    transition: none;
  }
}
</style>
