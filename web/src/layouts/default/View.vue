<script lang="ts" setup>
/*
 * App-Rahmen.
 *  - Desktop: feste Seitenleiste (einklappbar), Kopfzeile mit Live-Status.
 *  - Handy:   Kopfzeile mit Seitentitel und Live-Status (mit Zustandssymbol), Navigation unten.
 *  - überall: fixierte Warnleiste (Verbindung/veraltete Daten, Ton gesperrt), globale Dialoge:
 *    Hinweis-Warteschlange (Ereignisse der Engine), Schutzabschaltung, Wiederaufnahme nach Neustart,
 *    PIN-Abfrage, Rückfragen und Kurzmeldungen.
 *  - Kesselansicht (meta.bare): ohne Navigation, Dialoge und Warnleiste bleiben aktiv.
 */
import { formatDuration, useBrewCommands, useBrewDisplay } from "@/composables/useBrew";
import { audioState, installAudioUnlock, setAlarm, setAlarmSettingsSource, unlockAudio } from "@/helpers/alerts";
import { apiErrorText } from "@/helpers/apiErrors";
import { askConfirm, pendingConfirm } from "@/helpers/confirm";
import { navGroups } from "@/helpers/navigation";
import { closeToast, currentToast, toast } from "@/helpers/toast";
import { setKeepAwake } from "@/helpers/wakeLock";
import WebConn, { connectionOk, pinLockedUntil, pinPrompt, storePin } from "@/helpers/webConn";
import { useAppStore } from "@/store/app";
import { useClientStore } from "@/store/client";
import type { IBrewEvent } from "@/store/live";
import { useLiveStore } from "@/store/live";
import {
  mdiAlertOctagon,
  mdiBellRing,
  mdiCheckCircle,
  mdiDotsHorizontal,
  mdiFire,
  mdiFlagCheckered,
  mdiFullscreen,
  mdiFullscreenExit,
  mdiHandBackRight,
  mdiImport,
  mdiLock,
  mdiMenuOpen,
  mdiPause,
  mdiPlayCircle,
  mdiPowerStandby,
  mdiReceiptTextClock,
  mdiRestore,
  mdiShieldAlert,
  mdiStop,
  mdiThermometerAlert,
  mdiVolumeOff,
  mdiWifiOff,
} from "@mdi/js";
import { computed, inject, onBeforeUnmount, onMounted, ref, watch } from "vue";
import { useI18n } from "vue-i18n";
import { useRoute, useRouter } from "vue-router";
import { useDisplay } from "vuetify";

const { t, te } = useI18n({ useScope: "global" });
const route = useRoute();
const router = useRouter();
const { mdAndUp, xs } = useDisplay();
const live = useLiveStore();
const appStore = useAppStore();
const clientStore = useClientStore();
const webConn = inject<WebConn>("webConn")!;
const brew = useBrewCommands();
const display = useBrewDisplay();

const rail = ref(false);
const version = ref<string>(import.meta.env.VITE_APP_VERSION);
if (import.meta.env.MODE === "development") {
  version.value = `${import.meta.env.VITE_APP_VERSION}-dev`;
}

const pageTitle = computed(() => {
  const key = route.meta?.title as string | undefined;
  return key ? t(key) : "ESP Brew Engine";
});
const isWide = computed(() => route.meta?.wide === true);
const bare = computed(() => route.meta?.bare === true);

// ------------------------------------------------------------------ Live-Status in der Kopfzeile
const offline = computed(() => !connectionOk.value || live.stale);
const toneColor = computed(() => (offline.value ? "medium-emphasis" : live.tone === "idle" ? "medium-emphasis" : live.tone));
const tempText = computed(() => (live.temperature == null ? "–" : `${live.temperature.toFixed(1)}${appStore.tempUnit}`));
const staleTime = computed(() => (live.lastDataAt == null ? "–" : new Date(live.lastDataAt).toLocaleTimeString()));

// Zustandssymbol (am Handy statt nur Farbe)
const statusIcon = computed(() => {
  if (offline.value) {
    return mdiWifiOff;
  }
  if (live.tone === "error") {
    return live.sensorFault && !live.faultOpen ? mdiThermometerAlert : mdiAlertOctagon;
  }
  if (live.running && live.waitingConfirm) {
    return mdiHandBackRight;
  }
  if (live.status === "Resumable") {
    return mdiRestore;
  }
  if (live.paused) {
    return mdiPause;
  }
  if (live.running) {
    return live.boiling ? mdiFire : mdiPlayCircle;
  }
  if (live.sensorFault || live.configFault) {
    return mdiShieldAlert;
  }
  return live.status === "Finished" ? mdiFlagCheckered : mdiPowerStandby;
});

// ------------------------------------------------------------------ fixierte Warnleiste
const stackEl = ref<HTMLElement | null>(null);
const stackHeight = ref(0);
let stackObserver: ResizeObserver | null = null;
const audioLocked = computed(() => audioState.value === "suspended");
const showStack = computed(() => offline.value || audioLocked.value);

// ------------------------------------------------------------------ Schutzabschaltung
// "Später" blendet den Dialog für genau diese Störung aus (Start bleibt gesperrt, Kopfzeile zeigt sie)
const faultKey = computed(() => {
  const lastFaultEvent = [...live.events].reverse().find((e) => e.kind === "fault");
  return `${live.faultCode ?? ""}|${live.fault ?? ""}|${lastFaultEvent?.seq ?? ""}`;
});
const faultDismissed = ref<string | null>(null);
const faultDialog = computed(() => live.loaded && live.faultOpen && faultDismissed.value !== faultKey.value);
const faultLater = () => {
  faultDismissed.value = faultKey.value;
};
const faultAck = async () => {
  if (await brew.ackFault()) {
    faultDismissed.value = faultKey.value;
  }
};

// Fühlerausfall im Lauf: Plan steht, Heizung aus → Alarm, bis jemand reagiert
const sensorAlarmDismissed = ref(false);
watch(
  () => live.sensorFault && live.running,
  (bad) => {
    if (!bad) {
      sensorAlarmDismissed.value = false;
    }
  },
);
const sensorDialog = computed(() => live.sensorFault && live.running && !sensorAlarmDismissed.value && !faultDialog.value);

// ------------------------------------------------------------------ Hinweis-Warteschlange
const pending = computed(() => live.pendingEvents);
const currentEvent = computed<IBrewEvent | null>(() => pending.value[0] ?? null);
const moreCount = computed(() => Math.max(0, pending.value.length - 1));
/*
 * "Später": blendet den Hinweisdialog aus, ohne zu quittieren (immer bedienbar, auch bei veralteten
 * Daten). Das Ereignis bleibt in der Warteschlange und erscheint wieder, sobald ein neueres Ereignis
 * eintrifft oder nach EVENT_SNOOZE_MS.
 */
const EVENT_SNOOZE_MS = 60000;
const eventSnooze = ref<{ maxSeq: number; until: number } | null>(null);
const eventSnoozed = computed(() => {
  const z = eventSnooze.value;
  if (z == null) {
    return false;
  }
  if (live.nowTick >= z.until) {
    return false;
  }
  return !pending.value.some((e) => e.seq > z.maxSeq);
});
const eventLater = () => {
  const maxSeq = pending.value.reduce((m, e) => Math.max(m, e.seq), 0);
  eventSnooze.value = { maxSeq, until: Date.now() + EVENT_SNOOZE_MS };
};
const eventDialog = computed(() => currentEvent.value != null && !eventSnoozed.value && !faultDialog.value && !sensorDialog.value);
// selbst quittierte seq (zur Unterscheidung "auf anderem Gerät bestätigt")
const localAcks = new Set<number>();

watch(
  () => currentEvent.value?.seq,
  (seq, oldSeq) => {
    if (oldSeq != null && !localAcks.has(oldSeq) && !live.pendingEvents.some((e) => e.seq === oldSeq)) {
      toast(t("notify.acked_elsewhere"), "info");
    }
  },
);

const eventTitle = (e: IBrewEvent) => {
  switch (e.kind) {
    case "finished":
      return t("notify.finished_title");
    case "fault":
      return t("fault.title");
    case "confirm":
      return e.name || t("notify.confirm_title");
    default:
      return e.name || t("notify.notification");
  }
};
const eventText = (e: IBrewEvent) => {
  if (e.kind === "fault") {
    return display.faultCodeText(e.name, e.message);
  }
  if (e.kind === "finished") {
    return e.name ? t("notify.finished_text", { name: e.name }) : t("notify.finished_manual");
  }
  return e.message;
};
const eventIcon = (e: IBrewEvent) => (e.kind === "fault" ? mdiAlertOctagon : e.kind === "finished" ? mdiFlagCheckered : e.kind === "confirm" ? mdiHandBackRight : mdiBellRing);
const eventColor = (e: IBrewEvent) => (e.kind === "fault" ? "error" : e.kind === "confirm" ? "warning" : e.kind === "finished" ? "success" : "primary");

// wartet dieses Ereignis noch auf "Bestätigen"?
const eventNeedsConfirm = computed(() => currentEvent.value?.kind === "confirm" && live.awaitingConfirm != null && live.awaitingConfirm.seq === currentEvent.value.seq);

// Folgeplan nach Programmende
const nextScheduleName = computed(() => {
  const e = currentEvent.value;
  if (e?.kind !== "finished") {
    return null;
  }
  const planName = e.name || live.lastScheduleName;
  const plan = appStore.mashSchedules.find((s) => s.name === planName);
  const next = plan?.nextSchedule;
  return next && appStore.mashSchedules.some((s) => s.name === next) ? next : null;
});

const ackEvent = async (e: IBrewEvent) => {
  localAcks.add(e.seq);
  const r = await brew.ackNotification(e.seq);
  if (!r.success) {
    localAcks.delete(e.seq);
  }
  return r.success;
};
const confirmEvent = async (e: IBrewEvent) => {
  localAcks.add(e.seq);
  if (!(await brew.confirmStep(e.seq))) {
    localAcks.delete(e.seq);
  }
};
const startNextSchedule = async (e: IBrewEvent, next: string) => {
  if (await ackEvent(e)) {
    // nur vorwählen, nie automatisch starten
    router.push({ path: "/control", query: { schedule: next } });
  }
};

// ------------------------------------------------------------------ Alarmton
setAlarmSettingsSource(() => clientStore.clientSettings);
const alarmRequest = computed(() => {
  if (faultDialog.value) {
    return { key: `fault-${faultKey.value}`, text: display.faultText.value, urgent: true };
  }
  if (sensorDialog.value) {
    return { key: "sensor", text: t("control.sensor_fault_running"), urgent: true };
  }
  const e = currentEvent.value;
  // ausgeblendeter Hinweis ("Später"): kein Alarm, bis er wieder erscheint
  if (e != null && eventDialog.value) {
    return { key: `ev-${e.seq}`, text: [eventTitle(e), eventText(e)].filter(Boolean).join(". "), urgent: e.kind === "fault" };
  }
  return null;
});
watch(alarmRequest, (a) => setAlarm(a), { immediate: true });

// ------------------------------------------------------------------ Wiederaufnahme nach Neustart
const resumeLater = ref<string | null>(null);
const resumeKey = computed(() => (live.resume == null ? null : `${live.resume.schedule}|${live.resume.savedAt}`));
const resumeDialog = computed(() => live.resume != null && !live.running && resumeLater.value !== resumeKey.value && !faultDialog.value);
const resumeRun = async () => {
  await brew.send("ResumeRun", null, t("resume.resumed"));
};
const discardRun = async () => {
  const ok = await askConfirm({
    title: t("resume.discard_title"),
    text: t("resume.discard_text"),
    action: t("resume.discard_action"),
    color: "error",
  });
  if (ok) {
    await brew.send("DiscardRun", null, t("resume.discarded"));
  }
};

// ------------------------------------------------------------------ unerwarteter Neustart
const BAD_RESET = ["panic", "int_wdt", "task_wdt", "wdt", "brownout"];
const RESET_KEY = "resetWarningAckBoot";
const bootTime = computed(() => (live.serverTime != null && live.uptime != null ? live.serverTime - live.uptime : null));
const resetAckedBoot = ref<number | null>(null);
try {
  const v = Number(localStorage.getItem(RESET_KEY));
  resetAckedBoot.value = Number.isFinite(v) && v > 0 ? v : null;
} catch {
  resetAckedBoot.value = null;
}
const showResetWarning = computed(() => {
  if (live.resetReason == null || !BAD_RESET.includes(live.resetReason) || bootTime.value == null) {
    return false;
  }
  // Toleranz 120 s: die Startzeit verschiebt sich leicht, wenn die Uhr nach dem Start gestellt wird
  return resetAckedBoot.value == null || Math.abs(resetAckedBoot.value - bootTime.value) > 120;
});
const resetReasonText = computed(() => (te(`reset.reasons.${live.resetReason}`) ? t(`reset.reasons.${live.resetReason}`) : (live.resetReason ?? "")));
const ackResetWarning = () => {
  if (bootTime.value == null) {
    return;
  }
  resetAckedBoot.value = bootTime.value;
  try {
    localStorage.setItem(RESET_KEY, String(Math.round(bootTime.value)));
  } catch {
    /* gilt dann bis zum Neuladen */
  }
};

// ------------------------------------------------------------------ Standard-AP-Passwort
const acceptApRisk = async () => {
  const ok = await askConfirm({
    title: t("banner.ap_accept_title"),
    text: t("banner.ap_accept_text"),
    action: t("banner.ap_accept_action"),
    color: "warning",
  });
  if (!ok) {
    return;
  }
  // vollständige Einstellungen frisch laden, nur das Flag ändern (PIN unverändert lassen)
  const r = await webConn.doPostRequest({ command: "GetSystemSettings", data: null });
  if (!r.success || r.data == null) {
    toast(apiErrorText(t, te, r, "general.load_failed"), "error");
    return;
  }
  // nur lesbare Felder nicht zurücksenden; die Ausgangspolarität (invertOutputs) NIE mitsenden –
  // sie darf nur mit ausdrücklicher Bestätigung in den Systemeinstellungen geändert werden
  const { apiPinSet: _pinSet, outputPolarityConfirmed: _polarity, invertOutputs: _invert, confirmOutputPolarity: _confirm, ...rest } = r.data;
  const data = { ...rest, acceptDefaultApPassword: true, apiPin: "********" };
  const s = await brew.send("SaveSystemSettings", data, t("general.saved"));
  if (s.success) {
    appStore.getSystemSettings();
  }
};

// ------------------------------------------------------------------ PIN
const pinInput = ref("");
const pinRemember = ref(false);
const pinNow = ref(Date.now());
let pinTimer: number | null = null;
const pinLockSeconds = computed(() => Math.max(0, Math.ceil((pinLockedUntil.value - pinNow.value) / 1000)));
watch(pinPrompt, (p) => {
  pinInput.value = "";
  if (p != null && pinTimer == null) {
    pinTimer = window.setInterval(() => {
      pinNow.value = Date.now();
    }, 1000);
  } else if (p == null && pinTimer != null) {
    window.clearInterval(pinTimer);
    pinTimer = null;
  }
});
const pinValid = computed(() => /^\d{4,8}$/.test(pinInput.value));
const submitPin = () => {
  if (!pinValid.value || pinPrompt.value == null || pinLockSeconds.value > 0) {
    return;
  }
  storePin(pinInput.value, pinRemember.value);
  pinPrompt.value.resolve(pinInput.value);
};
const cancelPin = () => pinPrompt.value?.resolve(null);

// ------------------------------------------------------------------ Kurzmeldung
const toastOpen = computed({
  get: () => currentToast.value != null,
  set: (v: boolean) => {
    if (!v && currentToast.value) {
      closeToast(currentToast.value.id, false);
    }
  },
});

// ------------------------------------------------------------------ Vollbild
const fullscreen = ref(false);
const toggleFullscreen = () => {
  if (document.fullscreenElement) {
    document.exitFullscreen();
  } else {
    document.documentElement.requestFullscreen({ navigationUI: "hide" }).catch(() => undefined);
  }
};
const onFullscreenChange = () => {
  fullscreen.value = document.fullscreenElement != null;
};

// untere Navigation: "Mehr" ist aktiv für alle Seiten außerhalb der drei Hauptziele
const bottomNav = computed(() => {
  const p = route.path.toLowerCase();
  if (p === "/" || p.startsWith("/control") || p.startsWith("/kettle")) {
    return "control";
  }
  if (p.startsWith("/mashschedules")) {
    return "schedules";
  }
  if (p.startsWith("/import")) {
    return "import";
  }
  return "more";
});

onMounted(() => {
  installAudioUnlock();
  document.addEventListener("fullscreenchange", onFullscreenChange);
  if (clientStore.clientSettings.keepAwake) {
    setKeepAwake(true);
  }
  if (typeof ResizeObserver !== "undefined") {
    stackObserver = new ResizeObserver(() => {
      stackHeight.value = stackEl.value?.offsetHeight ?? 0;
    });
  }
});
watch(stackEl, (el, old) => {
  if (old) {
    stackObserver?.unobserve(old);
  }
  if (el) {
    stackObserver?.observe(el);
    stackHeight.value = el.offsetHeight;
  } else {
    stackHeight.value = 0;
  }
});
onBeforeUnmount(() => {
  document.removeEventListener("fullscreenchange", onFullscreenChange);
  stackObserver?.disconnect();
  setAlarm(null);
});

const pageStyle = computed(() => {
  if (!showStack.value) {
    return {};
  }
  // Platz für die fixierte Warnleiste (Desktop oben, Handy unten über der Navigation)
  return mdAndUp.value ? { paddingTop: `${stackHeight.value}px` } : { paddingBottom: `${stackHeight.value + 8}px` };
});
</script>

<template>
  <v-app>
    <!-- Seitenleiste (Desktop) -->
    <v-navigation-drawer v-if="mdAndUp && !bare" permanent :rail="rail" width="260" class="be-drawer">
      <div class="d-flex align-center px-4 py-4 brand" :class="{ 'justify-center px-0': rail }">
        <v-avatar color="primary" size="34" rounded="lg">
          <v-icon :icon="mdiFire" color="black" size="20" />
        </v-avatar>
        <div v-if="!rail" class="ml-3">
          <div class="font-weight-bold" style="line-height: 1.1">Brew Engine</div>
          <div class="text-caption text-medium-emphasis">v{{ version }}</div>
        </div>
      </div>

      <v-list nav density="comfortable" class="pt-0">
        <template v-for="group in navGroups" :key="group.title">
          <v-list-subheader v-if="!rail">{{ t(group.title) }}</v-list-subheader>
          <v-divider v-else class="my-2" />
          <v-list-item
            v-for="item in group.items"
            :key="item.to"
            :to="item.to"
            :prepend-icon="item.icon"
            :title="t(item.title)"
            rounded="lg"
            color="primary"
            :active="item.to === '/control' ? bottomNav === 'control' : undefined" />
        </template>
      </v-list>

      <template v-slot:append>
        <div class="pa-2">
          <v-btn block variant="text" :icon="rail" @click="rail = !rail" :aria-label="t('general.collapse')">
            <v-icon :icon="mdiMenuOpen" :style="rail ? 'transform: scaleX(-1)' : ''" />
            <span v-if="!rail" class="ml-2">{{ t("general.collapse") }}</span>
          </v-btn>
        </div>
      </template>
    </v-navigation-drawer>

    <!-- Kopfzeile -->
    <v-app-bar v-if="!bare" flat density="comfortable" class="be-appbar">
      <v-app-bar-title>
        <span class="font-weight-bold">{{ pageTitle }}</span>
      </v-app-bar-title>

      <template v-slot:append>
        <span v-if="offline && !xs" class="text-caption text-medium-emphasis mr-2 tabular">{{ t("general.stand", { time: staleTime }) }}</span>
        <!-- Live-Status: Symbol + Temperatur + Zustand, Klick führt zur Steuerung -->
        <v-chip
          :to="bottomNav === 'control' ? undefined : '/control'"
          :color="toneColor"
          variant="tonal"
          class="mr-2 status-chip"
          size="default"
          :aria-label="`${t('control.status')}: ${display.statusLabel.value}, ${tempText}${offline ? `, ${t('general.stand', { time: staleTime })}` : ''}`">
          <v-icon :icon="statusIcon" size="18" class="mr-1" :class="{ pulse: live.running && !live.paused && !offline }" />
          <span class="tabular font-weight-bold" :class="{ 'stale-value': offline }">{{ tempText }}</span>
          <span class="ml-2 d-none d-sm-inline">{{ display.statusLabel.value }}</span>
        </v-chip>
        <v-btn v-if="mdAndUp" icon variant="text" @click="toggleFullscreen" :aria-label="t('general.fullscreen')">
          <v-icon :icon="fullscreen ? mdiFullscreenExit : mdiFullscreen" />
        </v-btn>
      </template>
    </v-app-bar>

    <v-main>
      <!-- fixierte Warnleiste: Desktop oben unter der Kopfzeile, Handy unten über der Navigation -->
      <div v-if="showStack" ref="stackEl" class="alert-stack" :class="mdAndUp || bare ? 'top' : 'bottom'" role="status" aria-live="polite">
        <div v-if="offline" class="conn-banner d-flex align-center px-4 py-2">
          <v-icon :icon="mdiWifiOff" size="18" class="mr-2 flex-none" />
          <span class="text-body-2">
            {{ connectionOk ? t("general.data_stale", { time: staleTime }) : t("general.connection_lost", { time: staleTime }) }}
          </span>
        </div>
        <button v-if="audioLocked" type="button" class="audio-banner d-flex align-center px-4 py-2 w-100" @click="unlockAudio">
          <v-icon :icon="mdiVolumeOff" size="18" class="mr-2 flex-none" />
          <span class="text-body-2 font-weight-bold">{{ t("audio.locked") }}</span>
        </button>
      </div>

      <div :class="bare ? 'page-bare' : isWide ? 'page-wide' : 'page'" :style="pageStyle">
        <!-- Hinweise, die nicht fixiert sein müssen -->
        <template v-if="!bare">
          <v-alert v-if="showResetWarning" type="warning" class="mb-3" :title="t('reset.title')">
            {{ t("reset.text", { reason: resetReasonText }) }}
            <template v-slot:append>
              <v-btn variant="text" size="large" @click="ackResetWarning">{{ t("general.ok") }}</v-btn>
            </template>
          </v-alert>
          <v-alert v-if="live.defaultApPassword" type="warning" class="mb-3" :icon="mdiShieldAlert" :title="t('banner.ap_title')">
            {{ t("banner.ap_text") }}
            <div class="d-flex flex-wrap ga-2 mt-2">
              <v-btn variant="flat" color="warning" to="/wifiSettings" size="large">{{ t("banner.ap_change") }}</v-btn>
              <v-btn variant="text" size="large" :disabled="!brew.canCommand.value" @click="acceptApRisk">{{ t("banner.ap_accept") }}</v-btn>
            </div>
          </v-alert>
        </template>

        <router-view v-slot="{ Component }">
          <keep-alive include="Control">
            <component :is="Component" />
          </keep-alive>
        </router-view>
      </div>
    </v-main>

    <!-- Navigation unten (Handy) -->
    <v-bottom-navigation v-if="!mdAndUp && !bare" :model-value="bottomNav" grow color="primary" class="be-bottomnav" height="64">
      <v-btn value="control" to="/control">
        <v-icon :icon="mdiFire" />
        <span>{{ t("links.brew_short") }}</span>
      </v-btn>
      <v-btn value="schedules" to="/mashschedules">
        <v-icon :icon="mdiReceiptTextClock" />
        <span>{{ t("links.schedules_short") }}</span>
      </v-btn>
      <v-btn value="import" to="/import">
        <v-icon :icon="mdiImport" />
        <span>{{ t("links.import") }}</span>
      </v-btn>
      <v-btn value="more" to="/more">
        <v-icon :icon="mdiDotsHorizontal" />
        <span>{{ t("links.more") }}</span>
      </v-btn>
    </v-bottom-navigation>

    <!-- Schutzabschaltung (auf jeder Seite, bis quittiert oder "Später") -->
    <v-dialog :model-value="faultDialog" max-width="480" persistent>
      <v-card class="pa-2 alarm-card">
        <v-card-item>
          <template v-slot:prepend>
            <v-avatar color="error"><v-icon :icon="mdiAlertOctagon" /></v-avatar>
          </template>
          <v-card-title class="text-h6 text-wrap">{{ t("fault.title") }}</v-card-title>
        </v-card-item>
        <v-card-text class="text-body-1">
          <p class="mb-2">{{ display.faultText.value }}</p>
          <p class="text-body-2 text-medium-emphasis">{{ t("fault.heater_off") }}</p>
        </v-card-text>
        <v-card-actions class="flex-wrap ga-2">
          <v-btn variant="text" size="large" @click="faultLater">{{ t("general.later") }}</v-btn>
          <v-spacer />
          <v-btn variant="tonal" size="large" to="/control" @click="faultLater">{{ t("links.control") }}</v-btn>
          <v-btn color="error" variant="flat" size="large" :disabled="!brew.canCommand.value" @click="faultAck">{{ t("fault.ack_button") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <!-- Fühlerausfall im Lauf -->
    <v-dialog :model-value="sensorDialog" max-width="460" persistent>
      <v-card class="pa-2 alarm-card">
        <v-card-item>
          <template v-slot:prepend>
            <v-avatar color="error"><v-icon :icon="mdiThermometerAlert" /></v-avatar>
          </template>
          <v-card-title class="text-h6 text-wrap">{{ t("control.sensor_fault_title") }}</v-card-title>
        </v-card-item>
        <v-card-text class="text-body-1">{{ t("control.sensor_fault_running") }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <!-- Stop immer erreichbar (auch bei veralteten Daten, nur gegen Doppeltipp gesperrt) -->
          <v-btn v-if="live.running" color="error" variant="outlined" size="large" :prepend-icon="mdiStop" :disabled="brew.stopping.value" :loading="brew.stopping.value" @click="brew.stopProgram">
            {{ t("control.stop") }}
          </v-btn>
          <v-btn variant="tonal" size="large" to="/control" @click="sensorAlarmDismissed = true">{{ t("links.control") }}</v-btn>
          <v-btn color="error" variant="flat" size="large" @click="sensorAlarmDismissed = true">{{ t("general.ok") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <!-- offene Hinweise / Ereignisse (ältestes zuerst; nicht durch Danebentippen schließbar) -->
    <v-dialog :model-value="eventDialog" max-width="480" persistent>
      <v-card v-if="currentEvent" class="pa-2" :class="{ 'alarm-card': currentEvent.kind === 'fault' }">
        <v-card-item>
          <template v-slot:prepend>
            <v-avatar :color="eventColor(currentEvent)" variant="tonal"><v-icon :icon="eventIcon(currentEvent)" /></v-avatar>
          </template>
          <v-card-title class="text-h6 text-wrap">{{ eventTitle(currentEvent) }}</v-card-title>
          <v-card-subtitle class="tabular">
            {{ t("notify.due_since", { time: display.formatClock(currentEvent.time) }) }}
            <template v-if="moreCount > 0"> · {{ t("notify.more", { n: moreCount }, moreCount) }}</template>
          </v-card-subtitle>
        </v-card-item>
        <v-card-text>
          <p v-if="eventText(currentEvent)" class="text-body-1" style="white-space: pre-line">{{ eventText(currentEvent) }}</p>
          <p v-if="currentEvent.kind === 'confirm' && eventNeedsConfirm" class="text-body-2 text-medium-emphasis mt-2">{{ t("notify.confirm_hint") }}</p>
          <p v-if="currentEvent.kind === 'confirm' && !eventNeedsConfirm" class="text-body-2 text-medium-emphasis mt-2">
            <v-icon :icon="mdiCheckCircle" size="16" color="success" class="mr-1" />{{ t("notify.already_confirmed") }}
          </p>
          <p v-if="currentEvent.kind === 'finished'" class="text-body-2 text-medium-emphasis mt-2">{{ t("notify.finished_hint") }}</p>
        </v-card-text>
        <v-card-actions class="flex-wrap ga-2">
          <!-- "Später" und Stop sind immer bedienbar (auch offline/veraltet); Hinweis bleibt offen -->
          <v-btn variant="text" size="large" @click="eventLater">{{ t("general.later") }}</v-btn>
          <v-btn v-if="live.running" color="error" variant="outlined" size="large" :prepend-icon="mdiStop" :disabled="brew.stopping.value" :loading="brew.stopping.value" @click="brew.stopProgram">
            {{ t("control.stop") }}
          </v-btn>
          <template v-if="eventNeedsConfirm">
            <v-btn variant="text" size="large" :disabled="!brew.canCommand.value" @click="ackEvent(currentEvent)">{{ t("notify.silence") }}</v-btn>
            <v-spacer />
            <v-btn color="warning" variant="flat" size="x-large" :disabled="!brew.canCommand.value" :loading="brew.busy.value" @click="confirmEvent(currentEvent)">
              {{ t("control.confirm") }}
            </v-btn>
          </template>
          <template v-else>
            <v-btn v-if="nextScheduleName" variant="tonal" size="large" :disabled="!brew.canCommand.value" @click="startNextSchedule(currentEvent, nextScheduleName)">
              {{ t("notify.start_next", { name: nextScheduleName }) }}
            </v-btn>
            <v-spacer />
            <v-btn :color="eventColor(currentEvent)" variant="flat" size="large" :disabled="!brew.canCommand.value" :loading="brew.busy.value" @click="ackEvent(currentEvent)">
              {{ t("general.done") }}
            </v-btn>
          </template>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <!-- Wiederaufnahme nach Neustart -->
    <v-dialog :model-value="resumeDialog && !eventDialog" max-width="480" persistent>
      <v-card v-if="live.resume" class="pa-2">
        <v-card-item>
          <template v-slot:prepend>
            <v-avatar color="warning" variant="tonal"><v-icon :icon="mdiRestore" /></v-avatar>
          </template>
          <v-card-title class="text-h6 text-wrap">{{ t("resume.title") }}</v-card-title>
        </v-card-item>
        <v-card-text>
          <div class="resume-grid text-body-1">
            <span class="label">{{ t("resume.plan") }}</span>
            <span>{{ live.resume.schedule ?? t("control.manual_run") }}</span>
            <template v-if="live.resume.schedule">
              <span class="label">{{ t("resume.step") }}</span>
              <span>{{ live.resume.stepName || t("control.step_of", { n: live.resume.stepIndex + 1, count: "?" }) }}</span>
            </template>
            <template v-else-if="live.resume.manualTarget != null">
              <span class="label">{{ t("control.target") }}</span>
              <span class="tabular">{{ live.resume.manualTarget.toFixed(1) }} {{ appStore.tempUnit }}</span>
            </template>
            <span class="label">{{ t("resume.remaining") }}</span>
            <span v-if="live.resume.remainingSeconds != null" class="tabular">{{ formatDuration(live.resume.remainingSeconds) }}</span>
            <span v-else>{{ t("resume.after_heatup") }}</span>
            <template v-if="live.resume.overrideTarget != null">
              <span class="label">{{ t("resume.override_target") }}</span>
              <span class="tabular">{{ live.resume.overrideTarget.toFixed(1) }} {{ appStore.tempUnit }}</span>
            </template>
            <template v-if="live.resume.paused != null">
              <span class="label">{{ t("resume.paused_label") }}</span>
              <span>{{ live.resume.paused ? t("resume.paused_yes") : t("resume.paused_no") }}</span>
            </template>
            <span class="label">{{ t("resume.saved_at") }}</span>
            <span class="tabular">{{ display.formatClock(live.resume.savedAt) }}</span>
          </div>
          <p class="text-body-2 text-medium-emphasis mt-3">{{ t("resume.hint") }}</p>
        </v-card-text>
        <v-card-actions class="flex-wrap ga-2">
          <v-btn variant="text" size="large" @click="resumeLater = resumeKey">{{ t("general.later") }}</v-btn>
          <v-spacer />
          <v-btn variant="tonal" color="error" size="large" :disabled="!brew.canCommand.value" @click="discardRun">{{ t("resume.discard") }}</v-btn>
          <v-btn color="primary" variant="flat" size="large" :disabled="!brew.canCommand.value" :loading="brew.busy.value" @click="resumeRun">{{ t("resume.resume") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <!-- PIN-Abfrage (von webConn ausgelöst) -->
    <v-dialog :model-value="pinPrompt != null" max-width="400" persistent>
      <v-card class="pa-2">
        <v-card-item>
          <template v-slot:prepend>
            <v-avatar color="primary" variant="tonal"><v-icon :icon="mdiLock" /></v-avatar>
          </template>
          <v-card-title class="text-h6 text-wrap">{{ t("pin.title") }}</v-card-title>
        </v-card-item>
        <v-card-text>
          <p class="text-body-2 mb-3">{{ t("pin.text") }}</p>
          <v-alert v-if="pinLockSeconds > 0" type="error" density="compact" class="mb-3">{{ t("errors.PIN_LOCKED", { s: pinLockSeconds }) }}</v-alert>
          <v-alert v-else-if="pinPrompt?.wrong" type="error" density="compact" class="mb-3">{{ t("pin.wrong") }}</v-alert>
          <v-text-field
            v-model="pinInput"
            :label="t('pin.label')"
            type="password"
            inputmode="numeric"
            autocomplete="one-time-code"
            maxlength="8"
            autofocus
            :rules="[(v: string) => /^\d{4,8}$/.test(v) || t('pin.format')]"
            @keydown.enter="submitPin" />
          <v-checkbox v-model="pinRemember" :label="t('pin.remember')" hide-details />
          <p class="text-caption text-medium-emphasis mt-2">{{ t("pin.stop_hint") }}</p>
        </v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" size="large" @click="cancelPin">{{ t("general.cancel") }}</v-btn>
          <v-btn color="primary" variant="flat" size="large" :disabled="!pinValid || pinLockSeconds > 0" @click="submitPin">{{ t("general.ok") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <!-- Rückfrage (askConfirm) -->
    <v-dialog :model-value="pendingConfirm != null" max-width="440" persistent>
      <v-card v-if="pendingConfirm" class="pa-2">
        <v-card-title class="text-h6 text-wrap">{{ pendingConfirm.title }}</v-card-title>
        <v-card-text class="text-body-1" style="white-space: pre-line">{{ pendingConfirm.text }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" size="large" @click="pendingConfirm.resolve(false)">{{ pendingConfirm.cancel ?? t("general.cancel") }}</v-btn>
          <v-btn :color="pendingConfirm.color ?? 'primary'" variant="flat" size="large" @click="pendingConfirm.resolve(true)">{{ pendingConfirm.action }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <!-- Kurzmeldung -->
    <v-snackbar v-model="toastOpen" :color="currentToast?.color" :timeout="currentToast?.timeout ?? 3500" :class="{ 'snack-above-nav': !mdAndUp && !bare }">
      {{ currentToast?.text }}
      <template v-slot:actions>
        <v-btn v-if="currentToast?.actionText" variant="text" size="large" @click="closeToast(currentToast!.id, true)">{{ currentToast?.actionText }}</v-btn>
        <v-btn variant="text" size="large" @click="toastOpen = false">{{ t("general.close") }}</v-btn>
      </template>
    </v-snackbar>
  </v-app>
</template>

<style scoped>
.be-appbar {
  background: rgba(var(--v-theme-background), 0.85) !important;
  backdrop-filter: saturate(1.4) blur(10px);
  border-bottom: 1px solid rgba(var(--v-border-color), var(--v-border-opacity));
}
.be-drawer {
  background: rgb(var(--v-theme-surface)) !important;
}
.be-bottomnav {
  border-top: 1px solid rgba(var(--v-border-color), var(--v-border-opacity));
  padding-bottom: env(safe-area-inset-bottom);
}
.status-chip {
  font-size: 0.95rem;
  min-height: 40px;
}
.stale-value {
  opacity: 0.5;
}
.alarm-card {
  border-color: rgb(var(--v-theme-error)) !important;
  border-width: 2px !important;
}
.alert-stack {
  position: fixed;
  z-index: 1005;
  left: var(--v-layout-left, 0);
  right: var(--v-layout-right, 0);
  box-shadow: 0 2px 10px rgba(0, 0, 0, 0.25);
}
.alert-stack.top {
  top: var(--v-layout-top, 0);
}
.alert-stack.bottom {
  bottom: calc(var(--v-layout-bottom, 64px));
}
.conn-banner {
  background: rgb(var(--v-theme-error));
  color: rgb(var(--v-theme-on-error));
}
.audio-banner {
  background: rgb(var(--v-theme-warning));
  color: rgb(var(--v-theme-on-warning));
  border: 0;
  text-align: left;
  min-height: 44px;
  cursor: pointer;
}
.flex-none {
  flex: none;
}
.resume-grid {
  display: grid;
  grid-template-columns: auto 1fr;
  gap: 6px 16px;
  align-items: baseline;
}
.page-wide {
  padding: 12px;
  max-width: 1600px;
  margin: 0 auto;
}
.page-bare {
  padding: 0;
}
@media (min-width: 960px) {
  .page-wide {
    padding: 20px 24px 40px;
  }
}
.pulse {
  animation: be-pulse-icon 1.6s ease-in-out infinite;
}
@keyframes be-pulse-icon {
  0%,
  100% {
    opacity: 1;
  }
  50% {
    opacity: 0.5;
  }
}
@media (prefers-reduced-motion: reduce) {
  .pulse {
    animation: none;
  }
}
</style>

<style>
/* Snackbar am Handy über der unteren Navigation */
.snack-above-nav .v-snackbar__wrapper {
  margin-bottom: calc(72px + env(safe-area-inset-bottom)) !important;
}
</style>
