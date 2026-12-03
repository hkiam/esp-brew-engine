<script lang="ts" setup>
/*
 * Kesselansicht: Vollbild-/Querformat-taugliche Anzeige mit sehr großer Schrift für den Blick aus
 * einigen Metern (Dampf, nasse Hände). Zeigt Ist, Soll, Phase, Restzeit, nächste Aktion und einen
 * Stop-Knopf (mit Rückfrage). Globale Dialoge (Hinweise, Störung) bleiben über das Layout aktiv.
 */
import { formatDuration, formatTemp, useBrewCommands, useBrewDisplay } from "@/composables/useBrew";
import { buildRunningTimeline } from "@/helpers/timeline";
import { setKeepAwake, wakeState } from "@/helpers/wakeLock";
import { connectionOk } from "@/helpers/webConn";
import { useClientStore } from "@/store/client";
import { useLiveStore } from "@/store/live";
import { mdiAlertOctagon, mdiArrowLeft, mdiBellOutline, mdiCheck, mdiFire, mdiFlagCheckered, mdiFullscreen, mdiFullscreenExit, mdiHandBackRight, mdiPause, mdiPowerStandby, mdiRestore, mdiStop, mdiThermometerAlert, mdiTrendingUp, mdiWifiOff } from "@mdi/js";
import { computed, onBeforeUnmount, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";

const { t } = useI18n({ useScope: "global" });
const live = useLiveStore();
const clientStore = useClientStore();
const brew = useBrewCommands();
const display = useBrewDisplay();

const offline = computed(() => !connectionOk.value || live.stale);
const staleTime = computed(() => (live.lastDataAt == null ? "–" : new Date(live.lastDataAt).toLocaleTimeString()));

const phaseInfo = computed(() => {
  switch (display.phase.value) {
    case "fault":
      return { text: t("kettle.phase_fault"), icon: mdiAlertOctagon, color: "error" };
    case "sensor":
      return { text: t("kettle.phase_sensor"), icon: mdiThermometerAlert, color: "error" };
    case "confirm":
      return { text: t("kettle.phase_confirm"), icon: mdiHandBackRight, color: "warning" };
    case "paused":
      return { text: t("kettle.phase_paused"), icon: mdiPause, color: "info" };
    case "boil":
      return { text: t("kettle.phase_boil"), icon: mdiFire, color: "heat" };
    case "hold":
      return { text: t("kettle.phase_hold"), icon: mdiCheck, color: "success" };
    case "ramp":
      return { text: t("kettle.phase_ramp"), icon: mdiTrendingUp, color: "primary" };
    case "manual":
      return { text: t("kettle.phase_manual"), icon: mdiTrendingUp, color: "primary" };
    case "finished":
      return { text: t("kettle.phase_finished"), icon: mdiFlagCheckered, color: "success" };
    case "resumable":
      return { text: t("kettle.phase_resumable"), icon: mdiRestore, color: "warning" };
    default:
      return { text: t("kettle.phase_idle"), icon: mdiPowerStandby, color: undefined };
  }
});

const remaining = computed(() => {
  if (!live.running || live.currentStep == null || live.waitingConfirm) {
    return null;
  }
  if (live.inOverTime) {
    return t("control.waiting_for_temp");
  }
  return live.stepRemaining == null ? "–" : formatDuration(live.stepRemaining);
});

// nächste Aktion: Bestätigung > nächster Hinweis > nächste Rast
const nextAction = computed(() => {
  if (live.waitingConfirm) {
    return { label: t("kettle.next_confirm"), text: live.awaitingConfirm?.name ?? "", time: null as string | null };
  }
  if (live.nextNotification) {
    const rem = live.nextNotification.time - live.serverNow / 1000;
    return { label: t("control.next_notification"), text: live.nextNotification.name, time: rem > 0 ? formatDuration(rem) : t("control.due") };
  }
  const tl = buildRunningTimeline(live.executionSteps);
  const cur = live.currentStep?.index ?? -1;
  const next = tl.find((s) => s.index > cur);
  if (live.running && next) {
    return { label: t("kettle.next_step"), text: `${next.name || t("control.this_step")} · ${formatTemp(next.temperature)} ${display.unit.value}`, time: display.formatClock(next.start) };
  }
  return null;
});

// Bildschirm anlassen
const keepAwake = computed({
  get: () => clientStore.clientSettings.keepAwake,
  set: (v: boolean) => {
    clientStore.clientSettings.keepAwake = v;
    clientStore.saveLocalSettings();
    setKeepAwake(v);
  },
});

const fullscreen = ref(document.fullscreenElement != null);
const onFs = () => {
  fullscreen.value = document.fullscreenElement != null;
};
const toggleFullscreen = () => {
  if (document.fullscreenElement) {
    document.exitFullscreen().catch(() => undefined);
  } else {
    document.documentElement.requestFullscreen({ navigationUI: "hide" }).catch(() => undefined);
  }
};
onMounted(() => document.addEventListener("fullscreenchange", onFs));
onBeforeUnmount(() => document.removeEventListener("fullscreenchange", onFs));
</script>

<template>
  <div class="kettle" :class="{ offline }">
    <div class="topbar d-flex align-center ga-2">
      <v-btn :icon="mdiArrowLeft" variant="text" to="/control" :aria-label="t('general.back')" />
      <div class="text-subtitle-1 font-weight-bold text-truncate mr-auto">{{ live.runningSchedule ?? (live.running ? t("control.manual_run") : t("kettle.title")) }}</div>
      <span v-if="offline" class="text-body-2 text-error tabular"><v-icon :icon="mdiWifiOff" size="18" class="mr-1" />{{ t("general.stand", { time: staleTime }) }}</span>
      <v-switch v-model="keepAwake" :label="t('wake.short')" hide-details density="compact" class="flex-grow-0 mx-2" />
      <span v-if="keepAwake" class="text-caption text-medium-emphasis d-none d-sm-inline">{{ t(`wake.state_${wakeState}`) }}</span>
      <v-btn :icon="fullscreen ? mdiFullscreenExit : mdiFullscreen" variant="text" :aria-label="t('general.fullscreen')" @click="toggleFullscreen" />
    </div>

    <div class="grid">
      <section class="temps" :aria-label="t('control.gauge_label', { temp: `${formatTemp(live.temperature)} ${display.unit.value}`, target: `${formatTemp(display.effectiveTarget.value)} ${display.unit.value}` })">
        <div class="label">{{ t("control.temperature") }}</div>
        <div class="big tabular value">{{ formatTemp(live.temperature) }}<span class="unit">{{ display.unit.value }}</span></div>
        <div class="label mt-2">{{ t("control.target") }}</div>
        <div class="mid tabular value target">{{ formatTemp(display.effectiveTarget.value) }}<span class="unit">{{ display.unit.value }}</span></div>
        <div v-if="display.heatEta.value && !offline" class="text-body-1 text-medium-emphasis mt-1">{{ t("control.eta", { time: display.formatClock(display.heatEta.value.at) }) }}</div>
      </section>

      <section class="state">
        <div class="phase" :class="phaseInfo.color ? `text-${phaseInfo.color}` : ''">
          <v-icon :icon="phaseInfo.icon" size="44" class="mr-2" />{{ phaseInfo.text }}
        </div>
        <div v-if="live.currentStep" class="text-h6 text-truncate">{{ live.currentStep.name || t("control.this_step") }} · {{ t("control.step_of", { n: live.currentStep.index + 1, count: live.currentStep.count }) }}</div>
        <div v-if="live.faultOpen" class="text-h6 text-error mt-1">{{ display.faultText.value }}</div>
        <div v-if="live.heatWaitPump && live.running" class="text-h6 text-warning mt-1">{{ t("control.heat_wait_pump") }}</div>

        <template v-if="remaining != null">
          <div class="label mt-3">{{ t("control.step_remaining") }}</div>
          <div class="big tabular value">{{ remaining }}</div>
        </template>

        <div v-if="nextAction" class="next mt-3">
          <div class="label">{{ nextAction.label }}</div>
          <div class="text-h5 font-weight-bold text-truncate"><v-icon :icon="mdiBellOutline" class="mr-1" />{{ nextAction.text }}</div>
          <div v-if="nextAction.time" class="text-h6 tabular text-medium-emphasis">{{ nextAction.time }}</div>
        </div>

        <div class="buttons mt-4">
          <v-btn v-if="live.running && live.waitingConfirm" color="warning" variant="flat" size="x-large" :prepend-icon="mdiCheck" :disabled="!brew.canCommand.value" @click="brew.confirmStep()">
            {{ t("control.confirm") }}
          </v-btn>
          <v-btn v-if="live.running || live.appSession" color="error" variant="flat" size="x-large" :prepend-icon="mdiStop" :disabled="brew.stopping.value" :loading="brew.stopping.value" @click="brew.stopProgram">{{ t("control.stop") }}</v-btn>
        </div>
      </section>
    </div>
  </div>
</template>

<style scoped>
.kettle {
  min-height: 100vh;
  min-height: 100dvh;
  display: flex;
  flex-direction: column;
  padding: 8px 16px 24px;
  padding-bottom: calc(24px + env(safe-area-inset-bottom));
  background: rgb(var(--v-theme-background));
}
.grid {
  flex: 1;
  display: grid;
  grid-template-columns: 1fr;
  gap: 24px;
  align-content: center;
}
@media (orientation: landscape) and (min-width: 600px) {
  .grid {
    grid-template-columns: 1fr 1fr;
    align-items: center;
  }
}
.big {
  font-size: clamp(4rem, 18vw, 11rem);
  font-weight: 750;
  line-height: 0.95;
  letter-spacing: -0.04em;
}
@media (orientation: landscape) {
  .big {
    font-size: clamp(4rem, 12vw, 11rem);
  }
}
.mid {
  font-size: clamp(2.5rem, 9vw, 5rem);
  font-weight: 700;
  line-height: 1;
}
.target {
  color: rgb(var(--v-theme-target-text, var(--v-theme-target)));
}
.unit {
  font-size: 0.35em;
  vertical-align: super;
  margin-left: 4px;
  opacity: 0.7;
}
.phase {
  display: flex;
  align-items: center;
  font-size: clamp(1.8rem, 6vw, 3rem);
  font-weight: 750;
  line-height: 1.1;
}
.offline .value {
  opacity: 0.4;
  filter: grayscale(1);
}
.buttons {
  display: flex;
  flex-wrap: wrap;
  gap: 12px;
}
.buttons .v-btn {
  min-height: 64px;
  font-size: 1.25rem;
  flex: 1 1 200px;
}
</style>
