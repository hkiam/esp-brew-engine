<script lang="ts" setup>
/*
 * Brau-Cockpit.
 *
 * Sicherheitsregeln für diese Seite:
 *  - Kein Befehl wird implizit gesendet (kein Debounce, kein Senden beim Verlassen eines Felds).
 *    Entwürfe (Sollwert, Leistung) gehen erst mit "Übernehmen" raus; leere oder ungültige Eingaben
 *    werden nie als 0 gesendet.
 *  - Stop/Überspringen/Quittieren nur mit Bestätigung, die die Folgen nennt. Überspringen und
 *    Verlängern senden die Rast, die beim Tippen angezeigt war (expectedStep).
 *  - Während ein Befehl läuft, sind alle Befehlsknöpfe gesperrt (kein Doppelklick) – außer Stop:
 *    Stop wird nie durch andere Befehle gesperrt, nur gegen einen doppelten Stop (stopping).
 *  - Veraltete Daten (> 6 s ohne Data): Werte grau, Countdowns stehen, Befehle gesperrt
 *    (Stop bleibt bedienbar, der Versuch schadet nicht).
 *  - Start ist gesperrt, solange ein Grund dagegen spricht; die Gründe werden alle genannt.
 *  - Rastenliste und Fortschritt kommen aus dem LAUFENDEN Plan der Engine.
 */
import NumberField from "@/components/NumberField.vue";
import TempGauge from "@/components/TempGauge.vue";
import { formatDuration, formatTemp, useBrewCommands, useBrewDisplay } from "@/composables/useBrew";
import TemperatureScale from "@/enums/TemperatureScale";
import { unlockAudio } from "@/helpers/alerts";
import { apiErrorText } from "@/helpers/apiErrors";
import { askConfirm } from "@/helpers/confirm";
import { maxTargetFor } from "@/helpers/number";
import { buildRunningTimeline } from "@/helpers/timeline";
import { toast } from "@/helpers/toast";
import { setKeepAwake, wakeState } from "@/helpers/wakeLock";
import WebConn, { connectionOk } from "@/helpers/webConn";
import type { IMashSchedule } from "@/interfaces/IMashSchedule";
import { useAppStore } from "@/store/app";
import { useClientStore } from "@/store/client";
import type { IBrewEvent } from "@/store/live";
import { useLiveStore } from "@/store/live";
import {
  mdiAlertOctagon,
  mdiBellAlertOutline,
  mdiBellCheckOutline,
  mdiBellOutline,
  mdiBluetooth,
  mdiCheck,
  mdiCheckCircle,
  mdiClose,
  mdiDeleteSweepOutline,
  mdiDownload,
  mdiFlagCheckered,
  mdiFlash,
  mdiHandBackRight,
  mdiMinus,
  mdiMonitorScreenshot,
  mdiPause,
  mdiPlay,
  mdiPlus,
  mdiRestore,
  mdiShieldAlert,
  mdiSkipNext,
  mdiStop,
  mdiThermometerAlert,
  mdiTimerPlusOutline,
  mdiWaterPump,
} from "@mdi/js";
import { Chart as ChartJS, Decimation, Filler, LineElement, LinearScale, PointElement, TimeScale, Tooltip } from "chart.js";
import "chartjs-adapter-dayjs-4";
import annotationPlugin from "chartjs-plugin-annotation";
import { computed, inject, onActivated, onBeforeUnmount, onDeactivated, onMounted, ref, shallowRef, watch } from "vue";
import { Line } from "vue-chartjs";
import { useI18n } from "vue-i18n";
import { useRoute } from "vue-router";
import { useTheme } from "vuetify";

defineOptions({ name: "Control" });

const { t, te } = useI18n({ useScope: "global" });
const webConn = inject<WebConn>("webConn")!;
const appStore = useAppStore();
const clientStore = useClientStore();
const live = useLiveStore();
const theme = useTheme();
const route = useRoute();
const brew = useBrewCommands();
const display = useBrewDisplay();
const { busy, stopping, canCommand, send } = brew;

ChartJS.register(Tooltip, PointElement, LineElement, TimeScale, LinearScale, Filler, Decimation, annotationPlugin);

const isF = computed(() => appStore.temperatureScale === TemperatureScale.Fahrenheit);
const maxTemp = computed(() => maxTargetFor(isF.value));
const unit = display.unit;
const effectiveTarget = display.effectiveTarget;
const round1 = (v: number) => Math.round(v * 10) / 10;
const clamp = (v: number, min: number, max: number) => Math.max(min, Math.min(max, v));
const offline = computed(() => !connectionOk.value || live.stale);

// ------------------------------------------------------------------ Start (Plan oder manuell)
const mode = ref<"plan" | "manual">("plan");
const selectedSchedule = ref<IMashSchedule | null>(null);
// null = Eingabe leer/ungültig (wird nie gesendet)
const defaultTarget = (f: boolean) => (f ? 149 : 65);
const manualTarget = ref<number | null>(defaultTarget(isF.value));
// Einheit geändert (z. B. Einstellungen erst nach dem Öffnen geladen, °C -> °F): unberührten
// Vorgabewert der neuen Einheit anpassen, eigene Eingaben umrechnen statt sie falsch zu deuten
watch(isF, (f, wasF) => {
  const v = manualTarget.value;
  if (v == null || f === wasF) {
    return;
  }
  if (v === defaultTarget(wasF)) {
    manualTarget.value = defaultTarget(f);
  } else {
    const conv = f ? (v * 9) / 5 + 32 : ((v - 32) * 5) / 9;
    manualTarget.value = clamp(Math.round(conv * 2) / 2, 0.5, maxTargetFor(f));
  }
});
const startStep = ref<number>(0);

const sortedSteps = (s: IMashSchedule | null) => (s == null ? [] : [...s.steps].sort((a, b) => a.index - b.index));
const scheduleMinutes = (s: IMashSchedule, from = 0) =>
  sortedSteps(s)
    .slice(from)
    .reduce((sum, st) => sum + (st.stepTime || 0) + (st.time || 0), 0);
const formatMinutes = (m: number) => {
  const h = Math.floor(m / 60);
  const min = Math.round(m % 60);
  return h > 0 ? t("general.hours_minutes", { h, m: String(min).padStart(2, "0") }) : t("general.minutes_short", { m: min });
};
const scheduleSubtitle = (s: IMashSchedule) => `${t("control.steps_count", { n: s.steps.length }, s.steps.length)} · ${formatMinutes(scheduleMinutes(s))}`;
const startStepItems = computed(() => sortedSteps(selectedSchedule.value).map((st, i) => ({ title: `${i + 1}. ${st.name || t("control.this_step")} (${formatTemp(st.temperature)} ${unit.value})`, value: i })));

watch(selectedSchedule, () => {
  startStep.value = 0;
});

// Vorwahl über die Adresse (z. B. "Folgeplan starten…" nach Programmende): nur vorwählen, nie starten
const applyQuerySchedule = () => {
  const name = route.query.schedule;
  if (typeof name !== "string" || name === "" || live.running) {
    return;
  }
  const s = appStore.mashSchedules.find((x) => x.name === name);
  if (s) {
    mode.value = "plan";
    selectedSchedule.value = s;
  }
};
watch(() => [route.query.schedule, appStore.mashSchedules], applyQuerySchedule, { immediate: true });

// gespeicherte Pläne neu geladen: Auswahl auf das neue Objekt umhängen (bzw. aufheben, wenn gelöscht)
watch(
  () => appStore.mashSchedules,
  (list) => {
    if (selectedSchedule.value != null) {
      selectedSchedule.value = list.find((s) => s.name === selectedSchedule.value?.name) ?? null;
    }
  },
);

interface IBlockReason {
  key: string;
  text: string;
  icon?: string;
}
// alle Gründe, die gegen einen Start sprechen (nicht nur der erste)
const startBlockReasons = computed<Array<IBlockReason>>(() => {
  const r: Array<IBlockReason> = [];
  if (!connectionOk.value || live.stale) {
    r.push({ key: "offline", text: t("control.block_offline") });
  }
  if (!appStore.systemSettingsLoaded) {
    r.push({ key: "settings", text: t("control.block_settings") });
  }
  if (live.faultOpen) {
    r.push({ key: "fault", text: t("control.block_fault", { reason: display.faultText.value }), icon: mdiAlertOctagon });
  }
  if (live.configFault) {
    r.push({ key: "config", text: t("control.block_config", { reason: live.configFault }), icon: mdiShieldAlert });
  }
  if (live.resume != null || live.status === "Resumable") {
    r.push({ key: "resume", text: t("control.block_resume"), icon: mdiRestore });
  }
  if (live.sensorFault) {
    r.push({ key: "sensor", text: t("control.block_sensor"), icon: mdiThermometerAlert });
  }
  if (mode.value === "plan" && selectedSchedule.value == null) {
    r.push({ key: "plan", text: t("control.block_no_plan") });
  }
  if (mode.value === "manual" && manualTarget.value == null) {
    r.push({ key: "target", text: t("control.invalid_target", { max: maxTemp.value }) });
  }
  return r;
});

const start = async () => {
  unlockAudio();
  if (startBlockReasons.value.length > 0 || busy.value) {
    return;
  }
  live.resetLog();
  if (mode.value === "manual") {
    const target = manualTarget.value;
    if (target == null) {
      return;
    }
    // Sollwert zuerst setzen; schlägt das fehl, wird nicht gestartet
    if (!(await send("SetTemp", { targetTemp: round1(target) })).success) {
      return;
    }
    await send("Start", { selectedMashSchedule: null });
  } else {
    const data: Record<string, unknown> = { selectedMashSchedule: selectedSchedule.value?.name ?? null };
    if (startStep.value > 0) {
      data.startStep = startStep.value;
    }
    await send("Start", data);
  }
};

const resumeRun = () => send("ResumeRun", null, t("resume.resumed"));
const discardRun = async () => {
  const ok = await askConfirm({ title: t("resume.discard_title"), text: t("resume.discard_text"), action: t("resume.discard_action"), color: "error" });
  if (ok) {
    await send("DiscardRun", null, t("resume.discarded"));
  }
};

// ------------------------------------------------------------------ Eingreifen (Entwürfe, erst mit "Übernehmen")
const targetEditing = ref(false);
const targetDraft = ref<number | null>(null);
const outputDraft = ref<number | null>(null);

const startTargetEdit = () => {
  targetDraft.value = Math.round((effectiveTarget.value || (isF.value ? 149 : 65)) * 2) / 2;
  targetEditing.value = true;
};
const nudge = (v: number | null, d: number) => clamp(round1((v ?? effectiveTarget.value ?? (isF.value ? 149 : 65)) + d), 0.5, maxTemp.value);
const applyTarget = async () => {
  const v = targetDraft.value;
  if (v == null || !(v > 0 && v <= maxTemp.value)) {
    toast(t("control.invalid_target", { max: maxTemp.value }), "error");
    return;
  }
  // neuer Sollwert: ausstehende Aufhebung des Sollwerts abbrechen (sonst würde sie ihn gleich löschen)
  cancelClear("target");
  if ((await send("SetTemp", { targetTemp: round1(v) }, t("control.target_applied"))).success) {
    targetEditing.value = false;
  }
};

const startOutputEdit = () => {
  outputDraft.value = live.manualOverrideOutput ?? Math.round((live.outputPercent ?? 50) / 5) * 5;
};
const applyOutput = async () => {
  if (outputDraft.value == null || outputDraft.value < 0 || outputDraft.value > 100) {
    toast(t("control.invalid_output"), "error");
    return;
  }
  // neue Leistung: ausstehende Aufhebung der Leistung abbrechen
  cancelClear("output");
  if ((await send("SetOverrideOutput", { output: Math.round(outputDraft.value) }, t("control.output_applied"))).success) {
    outputDraft.value = null;
  }
};

/*
 * Aufheben einer Übersteuerung: erst nach Ablauf der Rückgängig-Frist senden (kein Fehltipp auf das x).
 * Je Größe (Sollwert, Leistung) ein eigener Merker und Zeitgeber:
 *  - zwei Aufhebungen nacheinander werden beide gesendet,
 *  - ein neu gesetzter Wert derselben Größe bricht deren ausstehende Aufhebung ab,
 *  - eine neue Kurzmeldung löst die Aufhebung weder vorzeitig aus noch verschluckt sie
 *    (eigener Zeitgeber statt onExpire der Meldung).
 */
type ClearKind = "target" | "output";
const CLEAR_DELAY_MS = 5000;
const pendingClears = ref<Record<ClearKind, boolean>>({ target: false, output: false });
const clearTimers: Record<ClearKind, number | null> = { target: null, output: null };
const cancelClear = (what: ClearKind) => {
  const tm = clearTimers[what];
  if (tm != null) {
    window.clearTimeout(tm);
    clearTimers[what] = null;
  }
  pendingClears.value[what] = false;
};
const scheduleClear = (what: ClearKind) => {
  cancelClear(what);
  pendingClears.value[what] = true;
  clearTimers[what] = window.setTimeout(() => {
    clearTimers[what] = null;
    if (!pendingClears.value[what]) {
      return;
    }
    pendingClears.value[what] = false;
    if (what === "target") {
      send("SetTemp", { targetTemp: null }, undefined, { force: true });
    } else {
      send("SetOverrideOutput", { output: null }, undefined, { force: true });
    }
  }, CLEAR_DELAY_MS);
  toast(what === "target" ? t("control.override_clearing") : t("control.output_clearing"), "info", {
    timeout: CLEAR_DELAY_MS,
    actionText: t("general.undo"),
    action: () => cancelClear(what),
  });
};
// Rückgängig auch über den Chip selbst (die Kurzmeldung kann inzwischen ersetzt sein)
const undoClear = (what: ClearKind) => {
  if (pendingClears.value[what]) {
    cancelClear(what);
    toast(t("control.clear_undone"), "info");
  }
};
// Übersteuerung inzwischen anderswo geändert/aufgehoben: ausstehende Aufhebung gilt nicht mehr
watch(
  () => live.manualOverrideTemperature,
  (v, old) => {
    if (v !== old && pendingClears.value.target) {
      cancelClear("target");
    }
  },
);
watch(
  () => live.manualOverrideOutput,
  (v, old) => {
    if (v !== old && pendingClears.value.output) {
      cancelClear("output");
    }
  },
);
onBeforeUnmount(() => {
  // Seite verlassen: ausstehende Aufhebungen nicht mehr stillschweigend senden
  (["target", "output"] as Array<ClearKind>).forEach((k) => {
    if (pendingClears.value[k]) {
      cancelClear(k);
      toast(t("control.clear_cancelled_leave"), "warning");
    }
  });
});

// Lauf zu Ende: offene Entwürfe und ausstehende Aufhebungen verwerfen
watch(
  () => live.running,
  (r) => {
    if (!r) {
      targetEditing.value = false;
      outputDraft.value = null;
      cancelClear("target");
      cancelClear("output");
    }
  },
);

// Rast gewechselt, während ein Entwurf offen ist: Entwurf schließen und Bescheid geben (der Wert
// bezog sich auf die vorige Rast und soll nicht versehentlich in die neue übernommen werden)
watch(
  () => live.currentStep?.index,
  (idx, oldIdx) => {
    if (idx === oldIdx || oldIdx === undefined) {
      return;
    }
    if (targetEditing.value || outputDraft.value != null) {
      targetEditing.value = false;
      outputDraft.value = null;
      toast(t("control.draft_closed_step_changed"), "warning", { timeout: 8000 });
    }
  },
);

// ------------------------------------------------------------------ Rührwerk
const stirInterval = ref<Array<number>>([0, 3]);
const stirMax = ref<number | null>(6);
const stirRunning = computed(() => live.stirStatus === "Running");
const stirLabel = computed(() => {
  const key = `control.stir_${(live.stirStatus || "").toLowerCase()}`;
  return te(key) ? t(key) : live.stirStatus || "–";
});
watch(stirMax, (m) => {
  if (m != null && stirInterval.value[1] > m) {
    stirInterval.value = [Math.min(stirInterval.value[0], m), m];
  }
});
const startStir = () => {
  if (stirMax.value == null) {
    toast(t("general.invalid_input"), "error");
    return;
  }
  send("StartStir", { max: stirMax.value, intervalStart: stirInterval.value[0], intervalStop: stirInterval.value[1] });
};
const stopStir = () => send("StopStir");

// ------------------------------------------------------------------ Bildschirm anlassen
const keepAwake = computed({
  get: () => clientStore.clientSettings.keepAwake,
  set: (v: boolean) => {
    clientStore.clientSettings.keepAwake = v;
    clientStore.saveLocalSettings();
    setKeepAwake(v);
  },
});
const wakeText = computed(() => t(`wake.state_${wakeState.value}`));

// ------------------------------------------------------------------ Anzeige
const targetText = computed(() => (effectiveTarget.value && effectiveTarget.value > 0 ? `${formatTemp(effectiveTarget.value)} ${unit.value}` : "–"));
const gaugeLabel = computed(() =>
  t("control.gauge_label", {
    temp: live.temperature == null ? "–" : `${formatTemp(live.temperature)} ${unit.value}`,
    target: targetText.value,
  }),
);

const delta = computed(() => {
  if (live.temperature == null || effectiveTarget.value == null || effectiveTarget.value <= 0) {
    return null;
  }
  return effectiveTarget.value - live.temperature;
});

const bleLabel = computed(() => {
  const b = live.ble;
  if (b == null || !b.enabled || (b.connections === 0 && !b.sessionActive)) {
    return null;
  }
  const phaseKey = `control.ble_phase_${b.phase}`;
  const phase = te(phaseKey) ? t(phaseKey) : b.phase;
  return `${b.connections > 0 ? t("control.ble_connected") : t("control.ble_disconnected")} · ${phase}`;
});

// ------------------------------------------------------------------ Rasten (laufender Plan bzw. Vorschau)
const runningTimeline = computed(() => buildRunningTimeline(live.executionSteps));

const timeline = computed(() => {
  if (live.running) {
    const cur = live.currentStep ? live.currentStep.index : -1;
    return runningTimeline.value.map((st) => ({
      key: `r${st.index}`,
      name: st.name,
      temperature: st.temperature,
      ramp: st.rampMinutes,
      hold: st.holdMinutes,
      state: st.index < cur ? "done" : st.index === cur ? "current" : "upcoming",
    }));
  }
  if (mode.value !== "plan" || selectedSchedule.value == null) {
    return [];
  }
  return sortedSteps(selectedSchedule.value).map((st, i) => ({
    key: `p${i}`,
    name: st.name,
    temperature: st.temperature,
    ramp: st.stepTime || 0,
    hold: st.time || 0,
    state: i < startStep.value ? "skipped" : "upcoming",
  }));
});

const currentGroup = computed(() => {
  const cs = live.currentStep;
  return cs == null ? null : (runningTimeline.value.find((g) => g.index === cs.index) ?? null);
});

// Fortschritt der aktuellen Rast (0–100) aus den Zeiten des laufenden Plans
const stepProgress = computed(() => {
  const g = currentGroup.value;
  if (g == null || live.stepRemaining == null) {
    return 0;
  }
  const total = g.end - g.start;
  if (total <= 0) {
    return 0;
  }
  return clamp(100 - (live.stepRemaining / total) * 100, 0, 100);
});

const notificationRemaining = computed(() => (live.nextNotification == null ? null : live.nextNotification.time - live.serverNow / 1000));

// Beschreibung eines Hinweises im Plan (Vorschau, noch nicht gestartet)
const describeNotification = (n: { timeFromStart: number; ref?: string; stepIndex?: number }, s: IMashSchedule) => {
  const st = sortedSteps(s).find((x) => x.index === n.stepIndex) ?? sortedSteps(s)[n.stepIndex ?? 0];
  const name = st?.name || t("control.this_step");
  if (n.ref === "stepStart") {
    return t("control.note_after_step_start", { m: n.timeFromStart, name });
  }
  if (n.ref === "stepEnd") {
    return t("control.note_before_step_end", { m: n.timeFromStart, name });
  }
  return t("control.note_after_start", { m: n.timeFromStart });
};

const upcomingNotifications = computed(() => {
  if (live.running) {
    const now = live.serverNow / 1000;
    return live.notifications
      .filter((n) => !n.done && n.timePoint != null && n.timePoint >= now - 5)
      .sort((a, b) => (a.timePoint ?? 0) - (b.timePoint ?? 0))
      .map((n) => ({ name: n.name, when: display.formatClock(n.timePoint ?? 0) }));
  }
  const s = mode.value === "plan" ? selectedSchedule.value : null;
  return (s?.notifications ?? []).map((n) => ({ name: n.name, when: describeNotification(n, s!) }));
});

const noHardwareBuzzer = computed(() => appStore.systemSettings != null && !appStore.systemSettings.buzzerPin);

// ------------------------------------------------------------------ Hinweisverlauf (erledigt/offen)
const eventHistory = computed(() =>
  [...live.events]
    .sort((a, b) => b.seq - a.seq)
    .map((e) => ({
      ...e,
      open: e.seq > live.notifyAckSeq && !e.acked,
    })),
);
const eventLabel = (e: IBrewEvent) => {
  if (e.kind === "finished") {
    return t("notify.finished_title");
  }
  if (e.kind === "fault") {
    return `${t("fault.title")}: ${display.faultCodeText(e.name, e.message)}`;
  }
  return e.name || (e.kind === "confirm" ? t("notify.confirm_title") : t("notify.notification"));
};

// ------------------------------------------------------------------ Diagramm
const range = ref<"30" | "120" | "all">("120");
const colors = computed(() => {
  const c = theme.current.value.colors as Record<string, string>;
  const dark = theme.current.value.dark;
  return {
    actual: c.primary,
    target: c.target ?? c.secondary,
    text: dark ? "rgba(255,255,255,0.6)" : "rgba(0,0,0,0.65)",
    grid: dark ? "rgba(255,255,255,0.06)" : "rgba(0,0,0,0.07)",
    now: dark ? "rgba(255,255,255,0.3)" : "rgba(0,0,0,0.3)",
    note: c.info,
  };
});

const hexA = (hex: string, a: number) => {
  const h = hex.replace("#", "");
  const n = Number.parseInt(h.length === 3 ? h.replace(/(.)/g, "$1$1") : h.slice(0, 6), 16);
  return `rgba(${(n >> 16) & 255},${(n >> 8) & 255},${n & 255},${a})`;
};

/*
 * Diagramm nicht an den Sekundentakt koppeln: "Jetzt" wird höchstens alle 15 s oder bei neuen
 * Verlaufsdaten nachgezogen; ist die Seite verborgen oder die Steuerung per keep-alive
 * deaktiviert, wird gar nicht gerechnet.
 */
const pageActive = ref(true);
const pageVisible = ref(!document.hidden);
const chartLive = computed(() => pageActive.value && pageVisible.value);
const chartNow = ref(Date.now());
const refreshChartNow = () => {
  if (chartLive.value) {
    chartNow.value = live.serverNow;
  }
};
const onVisibility = () => {
  pageVisible.value = !document.hidden;
};
let chartTimer: number | null = null;
onMounted(() => {
  document.addEventListener("visibilitychange", onVisibility);
  chartTimer = window.setInterval(refreshChartNow, 15000);
  refreshChartNow();
});
onBeforeUnmount(() => {
  document.removeEventListener("visibilitychange", onVisibility);
  if (chartTimer != null) {
    window.clearInterval(chartTimer);
  }
});
onActivated(() => {
  pageActive.value = true;
  refreshChartNow();
});
onDeactivated(() => {
  pageActive.value = false;
});
watch(chartLive, (v) => v && refreshChartNow());
watch(
  () => live.tempLogVersion,
  () => refreshChartNow(),
);

// Vorschau des gewählten Plans beginnt "jetzt" (wird beim Wechsel neu gesetzt)
const previewStart = ref(Math.floor(Date.now() / 1000));
const previewTemp = ref<number | null>(null);
watch([selectedSchedule, mode, startStep], () => {
  previewStart.value = Math.floor(live.serverNow / 1000);
  previewTemp.value = live.temperature;
});
const showPreview = computed(() => !live.running && mode.value === "plan" && selectedSchedule.value != null);

let lastChartData: any = null;
const chartData = computed<any>(() => {
  if (!chartLive.value && lastChartData != null) {
    return lastChartData;
  }
  const log = live.tempLog;
  // eslint-disable-next-line @typescript-eslint/no-unused-expressions
  live.tempLogVersion;
  const real: Array<{ x: number; y: number }> = new Array(log.length);
  for (let i = 0; i < log.length; i++) {
    real[i] = { x: log[i].time * 1000, y: log[i].temp };
  }
  // Engine loggt nur Änderungen: letzten Wert bis "jetzt" fortschreiben
  if (real.length > 0 && chartNow.value > real[real.length - 1].x) {
    real.push({ x: chartNow.value, y: real[real.length - 1].y });
  }

  const sched: Array<{ x: number; y: number }> = [];
  if (live.running && live.executionSteps.length > 0) {
    [...live.executionSteps].sort((a, b) => a.time - b.time).forEach((s) => sched.push({ x: s.time * 1000, y: s.temperature }));
  } else if (showPreview.value && selectedSchedule.value) {
    let tp = previewStart.value;
    if (previewTemp.value != null) {
      sched.push({ x: tp * 1000, y: previewTemp.value });
    }
    sortedSteps(selectedSchedule.value)
      .slice(startStep.value)
      .forEach((st) => {
        tp += st.stepTime * 60;
        sched.push({ x: tp * 1000, y: st.temperature });
        tp += st.time * 60;
        sched.push({ x: tp * 1000, y: st.temperature });
      });
  } else if (live.running && effectiveTarget.value) {
    // manueller Lauf: Sollwert als Linie
    const from = log.length ? log[0].time * 1000 : chartNow.value - 60000;
    sched.push({ x: from, y: effectiveTarget.value }, { x: chartNow.value + 600000, y: effectiveTarget.value });
  }

  lastChartData = {
    datasets: [
      {
        label: t("control.target"),
        data: sched,
        borderColor: colors.value.target,
        backgroundColor: hexA(colors.value.target, 0.1),
        borderWidth: 2,
        borderDash: [6, 4],
        fill: true,
        pointRadius: 0,
        tension: 0,
      },
      {
        label: t("control.temperature"),
        data: real,
        borderColor: colors.value.actual,
        backgroundColor: hexA(colors.value.actual, 0.15),
        borderWidth: 2.5,
        fill: false,
        pointRadius: 0,
        tension: 0,
      },
    ],
  };
  return lastChartData;
});

let lastChartOptions: any = null;
const chartOptions = computed<any>(() => {
  if (!chartLive.value && lastChartOptions != null) {
    return lastChartOptions;
  }
  const c = colors.value;
  const now = chartNow.value;
  let min: number | undefined;
  let max: number | undefined;
  if (range.value !== "all") {
    const span = Number(range.value) * 60 * 1000;
    const future = live.running || showPreview.value ? span * 0.35 : 60 * 1000;
    min = now - (span - future);
    max = now + future;
    if (showPreview.value) {
      // Vorschau: ab jetzt nach vorne
      min = now - 60 * 1000;
      max = now + span;
    }
  }

  const notes: Array<{ name: string; x: number }> = [];
  if (live.running) {
    live.notifications.forEach((n) => {
      if (n.timePoint != null) {
        notes.push({ name: n.name, x: n.timePoint * 1000 });
      }
    });
  } else if (showPreview.value && selectedSchedule.value) {
    // Vorschau: nur Hinweise mit Bezug Programmstart lassen sich ohne Lauf sicher einzeichnen
    selectedSchedule.value.notifications.filter((n) => (n.ref ?? "start") === "start").forEach((n) => notes.push({ name: n.name, x: (previewStart.value + n.timeFromStart * 60) * 1000 }));
  }
  const annotations: Record<string, any> = {
    now: { type: "line", xMin: now, xMax: now, borderColor: c.now, borderWidth: 1 },
  };
  notes.forEach((n, i) => {
    annotations[`n${i}`] = {
      type: "line",
      xMin: n.x,
      xMax: n.x,
      borderColor: hexA(c.note, 0.7),
      borderWidth: 1.5,
      borderDash: [3, 3],
      label: { content: n.name, display: true, position: "start", backgroundColor: hexA(c.note, 0.9), color: "#000", font: { size: 11, weight: "600" }, padding: 4, borderRadius: 4 },
    };
  });

  lastChartOptions = {
    responsive: true,
    maintainAspectRatio: false,
    animation: false,
    // Daten liegen bereits als {x: ms, y} aufsteigend vor: kein Parsing, Decimation möglich
    parsing: false,
    normalized: true,
    spanGaps: true,
    interaction: { mode: "nearest", axis: "x", intersect: false },
    scales: {
      x: {
        type: "time",
        min,
        max,
        time: { displayFormats: { second: "HH:mm", minute: "HH:mm", hour: "HH:mm" }, tooltipFormat: "HH:mm:ss" },
        ticks: { color: c.text, maxRotation: 0, autoSkipPadding: 20 },
        grid: { color: c.grid },
        border: { display: false },
      },
      y: {
        suggestedMin: isF.value ? 68 : 20,
        suggestedMax: isF.value ? 212 : 100,
        ticks: { color: c.text, callback: (v: number) => `${v}°` },
        grid: { color: c.grid },
        border: { display: false },
      },
    },
    plugins: {
      legend: { display: false },
      decimation: { enabled: true, algorithm: "lttb", samples: 600, threshold: 800 },
      tooltip: { callbacks: { label: (ctx: any) => `${ctx.dataset.label}: ${ctx.parsed.y == null ? "–" : ctx.parsed.y.toFixed(1)} ${unit.value}` } },
      annotation: { annotations },
    },
  };
  return lastChartOptions;
});

// ------------------------------------------------------------------ Brauprotokoll
const exporting = ref(false);
const csvCell = (v: string) => (/[",\n;]/.test(v) ? `"${v.replace(/"/g, '""')}"` : v);
const exportLog = async () => {
  if (exporting.value) {
    return;
  }
  exporting.value = true;
  try {
    const temps: Array<{ time: number; temp: number }> = [];
    const events: Array<{ time: number; type: string; text: string }> = [];
    let lastDate: number | null = null;
    // gestückelt wie Data: so lange nachladen, bis logComplete (Schutz: höchstens 500 Stücke)
    for (let i = 0; i < 500; i++) {
      const r = await webConn.doPostRequest({ command: "GetBrewLog", data: lastDate == null ? {} : { lastDate } });
      if (!r.success || r.data == null) {
        toast(apiErrorText(t, te, r, "control.log_export_failed"), "error");
        return;
      }
      const tl: Array<{ time: number; temp: number }> = Array.isArray(r.data.tempLog) ? r.data.tempLog : [];
      temps.push(...tl);
      if (i === 0 || lastDate != null) {
        // Ereignisse: beim ersten Stück vollständig; spätere Stücke können sie wiederholen
        (Array.isArray(r.data.events) ? r.data.events : []).forEach((e: any) => {
          if (!events.some((x) => x.time === e.time && x.type === e.type && x.text === e.text)) {
            events.push({ time: e.time, type: String(e.type ?? ""), text: String(e.text ?? "") });
          }
        });
      }
      if (r.data.logComplete !== false || tl.length === 0) {
        break;
      }
      lastDate = tl[tl.length - 1].time;
    }
    const rows: Array<{ time: number; line: string }> = [];
    temps.forEach((p) => rows.push({ time: p.time, line: `${new Date(p.time * 1000).toISOString()},${p.temp.toFixed(1)},` }));
    events.forEach((e) => rows.push({ time: e.time, line: `${new Date(e.time * 1000).toISOString()},,${csvCell(e.type ? `${e.type}: ${e.text}` : e.text)}` }));
    rows.sort((a, b) => a.time - b.time);
    const header = `${t("control.csv_time")},${t("control.csv_temp", { unit: unit.value })},${t("control.csv_event")}`;
    const blob = new Blob([`﻿${header}\n${rows.map((r) => r.line).join("\n")}\n`], { type: "text/csv;charset=utf-8" });
    const a = document.createElement("a");
    const stamp = new Date().toISOString().slice(0, 16).replace(/[:T]/g, "-");
    a.href = URL.createObjectURL(blob);
    a.download = `brewlog-${stamp}.csv`;
    document.body.appendChild(a);
    a.click();
    a.remove();
    window.setTimeout(() => URL.revokeObjectURL(a.href), 10000);
    toast(t("control.log_exported", { n: temps.length }));
  } finally {
    exporting.value = false;
  }
};
const clearLog = async () => {
  const ok = await askConfirm({ title: t("control.log_clear_title"), text: t("control.log_clear_text"), action: t("control.log_clear_action"), color: "error" });
  if (ok && (await send("ClearLog", null, t("control.log_cleared"))).success) {
    live.resetLog();
  }
};

onMounted(() => {
  previewStart.value = Math.floor(live.serverNow / 1000);
  previewTemp.value = live.temperature;
});
</script>

<template>
  <div class="cockpit">
    <!-- ============================================================ Alarme -->
    <v-alert v-if="live.faultOpen" type="error" variant="flat" class="mb-3" :icon="mdiAlertOctagon" :title="t('fault.title')">
      {{ display.faultText.value }}
      <div class="text-body-2 mt-1">{{ t("fault.restart_hint") }}</div>
      <v-btn class="mt-3" variant="outlined" size="large" :disabled="!canCommand" @click="brew.ackFault">{{ t("fault.ack_button") }}</v-btn>
    </v-alert>
    <v-alert v-if="live.configFault" type="warning" class="mb-3" :icon="mdiShieldAlert" :title="t('control.config_fault_title')">
      {{ live.configFault }}
      <div class="mt-2"><router-link to="/systemSettings">{{ t("control.config_fault_link") }}</router-link></div>
    </v-alert>
    <v-alert v-if="live.sensorFault" :type="live.running ? 'error' : 'warning'" class="mb-3" :icon="mdiThermometerAlert" :title="t('control.sensor_fault_title')">
      {{ live.running ? t("control.sensor_fault_running") : t("control.sensor_fault_idle") }}
    </v-alert>
    <v-alert v-if="live.appSession && !live.running" type="info" class="mb-3" :icon="mdiBluetooth" :title="t('control.app_session_title')">
      {{ live.appDelayedStart ? t("control.app_delayed_start") : t("control.app_session_idle") }}
      <div class="mt-2">
        <v-btn :prepend-icon="mdiStop" color="error" variant="flat" :disabled="stopping" :loading="stopping" @click="brew.stopProgram">{{ t("control.stop") }}</v-btn>
      </div>
    </v-alert>
    <v-alert v-if="live.running && live.heatWaitPump" type="warning" class="mb-3" :icon="mdiWaterPump" :title="t('control.heat_wait_pump')">
      {{ t("control.heat_wait_pump_hint") }}
    </v-alert>

    <v-row dense>
      <!-- ============================================================ Messwerte -->
      <v-col cols="12" md="5" lg="4">
        <v-card class="h-100 pa-4 d-flex flex-column">
          <div class="d-flex align-center flex-wrap ga-1">
            <v-chip :color="offline ? undefined : live.tone === 'idle' ? undefined : live.tone" variant="tonal" size="small">
              <span class="dot mr-2" :class="{ pulse: live.running && !live.paused && !offline }" />{{ display.statusLabel.value }}
            </v-chip>
            <v-spacer />
            <v-chip v-if="bleLabel" :prepend-icon="mdiBluetooth" size="small" variant="text" class="text-medium-emphasis">{{ bleLabel }}</v-chip>
            <v-btn :prepend-icon="mdiMonitorScreenshot" variant="text" size="small" class="touch" to="/kettle">{{ t("kettle.open") }}</v-btn>
          </div>

          <TempGauge
            :temp="live.temperature"
            :target="effectiveTarget"
            :unit="unit"
            :min="isF ? 50 : 10"
            :max="isF ? 220 : 105"
            :stale="offline"
            :aria-label="gaugeLabel"
            class="my-2">
            <div class="text-body-2 text-medium-emphasis mt-1 tabular" :class="{ 'stale-value': offline }"><span class="target-dot" /> {{ t("control.target") }} {{ targetText }}</div>
            <div v-if="delta != null && live.running && Math.abs(delta) >= 0.2 && !offline" class="text-caption text-medium-emphasis tabular">
              {{ delta > 0 ? t("control.delta_below", { k: delta.toFixed(1) }) : t("control.delta_above", { k: (-delta).toFixed(1) }) }}
            </div>
            <div v-if="display.heatEta.value && !offline" class="text-caption text-medium-emphasis tabular">
              {{ t("control.eta", { time: display.formatClock(display.heatEta.value.at) }) }}
            </div>
            <div v-if="offline" class="text-caption text-error">{{ t("control.stale") }}</div>
          </TempGauge>

          <div class="mt-auto">
            <div class="d-flex align-center mb-1">
              <v-icon :icon="mdiFlash" size="16" class="mr-1" color="heat" />
              <span class="label">{{ t("control.output") }}</span>
              <v-spacer />
              <span class="tabular font-weight-bold" :class="{ 'stale-value': offline }">{{ live.outputPercent ?? "–" }} %</span>
            </div>
            <v-progress-linear :model-value="live.outputPercent ?? 0" :color="offline ? 'grey' : 'heat'" height="10" rounded bg-opacity="0.12" />
            <div v-if="display.heatEta.value && !offline" class="text-caption text-medium-emphasis mt-1">{{ t("control.eta_hint") }}</div>
            <div v-if="live.manualOverrideTemperature != null || live.manualOverrideOutput != null || live.boiling" class="d-flex flex-wrap ga-2 mt-3">
              <v-chip
                v-if="live.manualOverrideTemperature != null"
                class="touch-chip"
                color="warning"
                variant="tonal"
                :closable="!pendingClears.target"
                :close-label="t('control.override_clear_label')"
                :disabled="!pendingClears.target && !canCommand"
                @click="undoClear('target')"
                @click:close="scheduleClear('target')">
                {{ pendingClears.target ? t("control.clearing") : `${t("control.overridden")} ${formatTemp(live.manualOverrideTemperature)} ${unit}` }}
              </v-chip>
              <v-chip
                v-if="live.manualOverrideOutput != null"
                class="touch-chip"
                color="warning"
                variant="tonal"
                :closable="!pendingClears.output"
                :close-label="t('control.output_clear_label')"
                :disabled="!pendingClears.output && !canCommand"
                @click="undoClear('output')"
                @click:close="scheduleClear('output')">
                {{ pendingClears.output ? t("control.clearing") : t("control.fixed_output", { pct: live.manualOverrideOutput }) }}
              </v-chip>
              <v-chip v-if="live.boiling" class="touch-chip" color="heat" variant="tonal">{{ t("control.boil_mode") }}</v-chip>
            </div>
            <div class="d-flex align-center mt-3">
              <v-switch v-model="keepAwake" :label="t('wake.label')" hide-details density="compact" class="flex-grow-0" />
              <span class="text-caption text-medium-emphasis ml-2">{{ keepAwake ? wakeText : "" }}</span>
            </div>
          </div>
        </v-card>
      </v-col>

      <!-- ============================================================ Ablauf -->
      <v-col cols="12" md="7" lg="8">
        <!-- laufendes Programm -->
        <v-card v-if="live.running" class="h-100 pa-4 d-flex flex-column">
          <div class="d-flex align-start">
            <div class="flex-grow-1 min-w-0">
              <div class="label">
                {{ live.runningSchedule ?? t("control.manual_run") }}
                <template v-if="live.currentStep"> · {{ t("control.step_of", { n: live.currentStep.index + 1, count: live.currentStep.count }) }}</template>
              </div>
              <div class="text-h5 font-weight-bold text-truncate mt-1">
                {{ live.currentStep ? live.currentStep.name || t("control.this_step") : t("control.hold_target") }}
              </div>
              <div class="text-body-2 text-medium-emphasis">{{ display.phaseLabel.value }}</div>
            </div>
            <div v-if="live.currentStep && !live.waitingConfirm" class="text-right ml-4">
              <div class="label">{{ live.inOverTime ? t("control.waiting_for_temp") : t("control.step_remaining") }}</div>
              <div class="countdown tabular" :class="{ 'stale-value': offline }">{{ !live.inOverTime && live.stepRemaining != null ? formatDuration(live.stepRemaining) : "–" }}</div>
            </div>
          </div>

          <!-- Wartet auf Bestätigung (Malz zugeben, Läutern …) -->
          <div v-if="live.waitingConfirm" class="confirm-box my-3 pa-4">
            <div class="d-flex align-center mb-2">
              <v-icon :icon="mdiHandBackRight" color="warning" class="mr-2" />
              <span class="text-h6 font-weight-bold">{{ t("control.phase_confirm") }}</span>
            </div>
            <div v-if="live.awaitingConfirm" class="text-body-1 mb-1 font-weight-medium">{{ live.awaitingConfirm.name }}</div>
            <div v-if="live.awaitingConfirm?.message" class="text-body-2 mb-1" style="white-space: pre-line">{{ live.awaitingConfirm.message }}</div>
            <div v-if="live.awaitingConfirm" class="text-caption text-medium-emphasis mb-3 tabular">{{ t("control.waiting_since", { time: display.formatClock(live.awaitingConfirm.since) }) }}</div>
            <v-btn color="warning" variant="flat" size="x-large" block :prepend-icon="mdiCheck" :disabled="!canCommand" :loading="busy" @click="brew.confirmStep()">
              {{ t("control.confirm") }}
            </v-btn>
          </div>

          <v-progress-linear v-else-if="live.currentStep" :model-value="stepProgress" color="primary" height="6" rounded class="my-3" :indeterminate="live.inOverTime && !offline" />

          <div class="info-grid my-2">
            <div v-if="live.currentStep">
              <div class="label">{{ t("control.step_target") }}</div>
              <div class="text-h6 tabular">{{ formatTemp(live.currentStep.target) }} {{ unit }}</div>
            </div>
            <div v-if="live.currentStep">
              <div class="label">{{ t("control.program_end") }}</div>
              <div class="text-h6 tabular"><v-icon :icon="mdiFlagCheckered" size="18" class="mr-1" />{{ display.formatClock(live.currentStep.programEndTime) }}</div>
            </div>
            <div v-if="live.nextNotification" class="min-w-0">
              <div class="label">{{ t("control.next_notification") }}</div>
              <div class="text-h6 text-truncate">
                <v-icon :icon="mdiBellOutline" size="18" class="mr-1" />{{ live.nextNotification.name }}
                <span class="text-body-2 text-medium-emphasis tabular">
                  · {{ notificationRemaining != null && notificationRemaining > 0 ? formatDuration(notificationRemaining) : t("control.due") }}
                </span>
              </div>
            </div>
          </div>

          <v-spacer />
          <div class="actions mt-3">
            <div v-if="live.currentStep" class="actions-main">
              <v-btn
                :prepend-icon="live.paused ? mdiPlay : mdiPause"
                :color="live.paused ? 'primary' : undefined"
                :variant="live.paused ? 'flat' : 'tonal'"
                :disabled="!canCommand"
                :data-paused="String(live.paused)"
                size="large"
                @click="brew.pauseResume">
                {{ live.paused ? t("control.resume") : t("control.pause") }}
              </v-btn>
              <v-btn :prepend-icon="mdiTimerPlusOutline" variant="tonal" :disabled="!canCommand" size="large" :aria-label="t('control.extend_label', { min: 5 })" @click="brew.extendStep(5)">
                {{ t("control.extend_short", { min: 5 }) }}
              </v-btn>
              <v-btn :prepend-icon="mdiSkipNext" variant="tonal" :disabled="!canCommand" size="large" @click="brew.skipStep">{{ t("control.skip_short") }}</v-btn>
            </div>
            <!-- Stop: bewusst abgesetzt, immer bedienbar (auch offline ein Versuch), mit Rückfrage -->
            <v-btn :prepend-icon="mdiStop" color="error" variant="flat" size="large" class="stop-btn" :disabled="stopping" :loading="stopping" @click="brew.stopProgram">{{ t("control.stop") }}</v-btn>
          </div>
        </v-card>

        <!-- Start -->
        <v-card v-else class="h-100 pa-4 d-flex flex-column">
          <div class="d-flex align-center mb-4 flex-wrap ga-2">
            <div class="text-h6 font-weight-bold mr-auto">{{ live.status === "Finished" ? t("control.finished_title") : t("control.start_title") }}</div>
            <v-btn-toggle v-model="mode" mandatory density="comfortable" variant="outlined" divided rounded="lg" color="primary">
              <v-btn value="plan" class="touch">{{ t("control.mode_plan") }}</v-btn>
              <v-btn value="manual" class="touch">{{ t("control.mode_manual") }}</v-btn>
            </v-btn-toggle>
          </div>

          <template v-if="mode === 'plan'">
            <v-select
              v-model="selectedSchedule"
              class="flex-grow-0"
              :items="appStore.mashSchedules"
              item-title="name"
              :label="t('control.mashSchedule')"
              :no-data-text="t('control.no_schedules')"
              hide-details
              return-object
              :item-props="(s: IMashSchedule) => ({ subtitle: scheduleSubtitle(s) })">
              <template v-slot:selection="{ item }"><span class="text-truncate">{{ item.title }}</span></template>
            </v-select>
            <template v-if="selectedSchedule">
              <div class="text-body-2 text-medium-emphasis mt-2">
                {{ scheduleSubtitle(selectedSchedule) }} ·
                {{ t("control.plan_end_at", { time: display.formatClock(Math.floor(live.serverNow / 1000) + scheduleMinutes(selectedSchedule, startStep) * 60) }) }}
              </div>
              <v-select
                v-if="selectedSchedule.steps.length > 1"
                v-model="startStep"
                class="flex-grow-0 mt-4"
                :items="startStepItems"
                :label="t('control.start_step')"
                hide-details />
              <v-alert v-if="startStep > 0" type="warning" density="compact" class="mt-2">{{ t("control.start_step_hint", { n: startStep }, startStep) }}</v-alert>
            </template>
            <div v-else-if="appStore.mashSchedules.length === 0" class="text-body-2 text-medium-emphasis mt-2">
              <router-link to="/mashschedules">{{ t("control.create_schedule") }}</router-link>
            </div>
          </template>

          <template v-else>
            <div class="label mb-2">{{ t("control.hold_target") }}</div>
            <div class="d-flex align-start ga-2">
              <v-btn :icon="mdiMinus" variant="tonal" size="large" :aria-label="t('control.target_minus', { k: 1 })" @click="manualTarget = nudge(manualTarget, -1)" />
              <NumberField
                v-model="manualTarget"
                :min="0"
                min-exclusive
                :max="maxTemp"
                :decimals="1"
                :suffix="unit"
                :aria-label="t('control.hold_target')"
                class="target-input" />
              <v-btn :icon="mdiPlus" variant="tonal" size="large" :aria-label="t('control.target_plus', { k: 1 })" @click="manualTarget = nudge(manualTarget, 1)" />
            </div>
            <div class="text-body-2 text-medium-emphasis mt-2">{{ t("control.manual_hint") }}</div>
          </template>

          <v-spacer />
          <div class="mt-5 flex-grow-0">
            <v-btn
              color="primary"
              variant="flat"
              size="x-large"
              block
              class="start-btn"
              :prepend-icon="mdiPlay"
              :loading="busy"
              :disabled="startBlockReasons.length > 0 || busy"
              @click="start">
              {{ t("control.start") }}
            </v-btn>
            <div v-if="startBlockReasons.length" class="mt-3" role="status">
              <div v-for="r in startBlockReasons" :key="r.key" class="block-reason text-body-2 mb-2">
                <div class="d-flex align-start">
                  <v-icon v-if="r.icon" :icon="r.icon" size="18" class="mr-2 mt-0" />
                  <span>{{ r.text }}</span>
                </div>
                <div v-if="r.key === 'fault'" class="mt-2">
                  <v-btn color="error" variant="tonal" size="large" :disabled="!canCommand" @click="brew.ackFault">{{ t("fault.ack_button") }}</v-btn>
                </div>
                <div v-if="r.key === 'resume'" class="mt-2 d-flex flex-wrap ga-2">
                  <v-btn color="primary" variant="tonal" size="large" :disabled="!canCommand" @click="resumeRun">{{ t("resume.resume") }}</v-btn>
                  <v-btn color="error" variant="text" size="large" :disabled="!canCommand" @click="discardRun">{{ t("resume.discard") }}</v-btn>
                </div>
              </div>
            </div>
            <div v-if="live.defaultApPassword" class="text-body-2 mt-2 text-warning-strong">{{ t("control.warn_default_ap") }}</div>
          </div>
        </v-card>
      </v-col>

      <!-- ============================================================ Rasten -->
      <v-col v-if="timeline.length" cols="12" lg="4" order-lg="2">
        <v-card class="pa-4 h-100">
          <div class="text-subtitle-1 font-weight-bold mb-3">{{ live.running ? t("control.steps_running") : t("control.steps") }}</div>
          <div class="timeline">
            <div v-for="(st, i) in timeline" :key="st.key" class="tl-item" :class="st.state">
              <div class="tl-marker">
                <v-icon v-if="st.state === 'done'" :icon="mdiCheckCircle" size="24" color="success" />
                <span v-else class="tl-num">{{ i + 1 }}</span>
              </div>
              <div class="tl-body">
                <div class="d-flex align-baseline">
                  <span class="font-weight-medium text-truncate mr-auto">{{ st.name || t("control.this_step") }}</span>
                  <span class="tabular font-weight-bold ml-2">{{ formatTemp(st.temperature) }} {{ unit }}</span>
                </div>
                <div class="text-caption text-medium-emphasis tabular">
                  <template v-if="st.state === 'skipped'">{{ t("control.step_skipped") }} · </template>
                  <template v-if="st.ramp > 0">{{ t("control.ramp_min", { n: st.ramp }) }} · </template>{{ t("control.hold_min", { n: st.hold }) }}
                </div>
              </div>
            </div>
          </div>
          <template v-if="upcomingNotifications.length">
            <div class="label mt-2 mb-2">{{ t("control.notifications") }}</div>
            <div v-for="(n, i) in upcomingNotifications.slice(0, 6)" :key="`n${i}`" class="d-flex align-center text-body-2 mb-1">
              <v-icon :icon="mdiBellOutline" size="16" class="mr-2 text-medium-emphasis" />
              <span class="text-truncate mr-auto">{{ n.name }}</span>
              <span class="tabular text-medium-emphasis ml-2 text-right">{{ n.when }}</span>
            </div>
          </template>
        </v-card>
      </v-col>

      <!-- ============================================================ Verlauf -->
      <v-col cols="12" :lg="timeline.length ? 8 : 12" order-lg="1">
        <v-card class="pa-4">
          <div class="d-flex align-center mb-2 flex-wrap ga-3">
            <div class="text-subtitle-1 font-weight-bold mr-auto">{{ t("control.history") }}</div>
            <div class="legend text-caption">
              <span><i class="sw" :style="{ background: colors.actual }" />{{ t("control.temperature") }}</span>
              <span><i class="sw dashed" :style="{ borderColor: colors.target }" />{{ t("control.target") }}</span>
            </div>
            <v-btn-toggle v-model="range" mandatory variant="outlined" divided rounded="lg" class="range-toggle" :aria-label="t('control.range_label')">
              <v-btn value="30">{{ t("control.range_30") }}</v-btn>
              <v-btn value="120">{{ t("control.range_120") }}</v-btn>
              <v-btn value="all">{{ t("control.range_all") }}</v-btn>
            </v-btn-toggle>
          </div>
          <div class="chart-box">
            <Line :options="chartOptions" :data="chartData" />
          </div>
          <div class="d-flex flex-wrap ga-2 mt-3">
            <v-btn variant="tonal" :prepend-icon="mdiDownload" size="large" :loading="exporting" :disabled="!connectionOk" @click="exportLog">{{ t("control.log_export") }}</v-btn>
            <v-btn variant="text" :prepend-icon="mdiDeleteSweepOutline" size="large" :disabled="live.running || !canCommand" @click="clearLog">{{ t("control.log_clear") }}</v-btn>
          </div>
        </v-card>
      </v-col>

      <!-- ============================================================ Hinweise (Verlauf, damit Verpasstes nachlesbar ist) -->
      <v-col cols="12" md="6" order-lg="3">
        <v-card class="pa-4 h-100">
          <div class="text-subtitle-1 font-weight-bold mb-1">{{ t("control.events_title") }}</div>
          <div v-if="noHardwareBuzzer" class="text-caption text-medium-emphasis mb-2">{{ t("control.no_buzzer_hint") }}</div>
          <div v-if="eventHistory.length === 0" class="text-body-2 text-medium-emphasis">{{ t("control.events_empty") }}</div>
          <v-list v-else density="compact" class="py-0 event-list">
            <v-list-item v-for="e in eventHistory" :key="e.seq" class="px-0">
              <template v-slot:prepend>
                <v-icon :icon="e.open ? mdiBellAlertOutline : mdiBellCheckOutline" :color="e.open ? 'warning' : 'success'" class="mr-3" />
              </template>
              <v-list-item-title class="text-wrap">{{ eventLabel(e) }}</v-list-item-title>
              <v-list-item-subtitle class="tabular">
                {{ display.formatClock(e.time) }} · {{ e.open ? t("control.event_open") : t("control.event_done") }}
                <template v-if="e.message && e.kind === 'notification'"> · {{ e.message }}</template>
              </v-list-item-subtitle>
            </v-list-item>
          </v-list>
        </v-card>
      </v-col>

      <!-- ============================================================ Eingreifen -->
      <v-col cols="12" md="6" order-lg="4">
        <v-card class="pa-4 h-100">
          <div class="text-subtitle-1 font-weight-bold">{{ t("control.intervene") }}</div>
          <div class="text-caption text-medium-emphasis mb-3">{{ live.running ? t("control.intervene_hint") : t("control.intervene_idle") }}</div>

          <!-- Sollwert -->
          <div class="d-flex align-center">
            <div class="mr-auto">
              <div class="label">{{ t("control.target") }}</div>
              <div class="tabular font-weight-bold" :class="{ 'stale-value': offline }">{{ targetText }}</div>
            </div>
            <v-btn v-if="!targetEditing" variant="tonal" size="large" :disabled="!live.running || !canCommand" @click="startTargetEdit">{{ t("control.change") }}</v-btn>
          </div>
          <v-expand-transition>
            <div v-if="targetEditing" class="draft mt-2">
              <div class="d-flex align-start ga-2">
                <v-btn :icon="mdiMinus" variant="tonal" :aria-label="t('control.target_minus', { k: 0.5 })" @click="targetDraft = nudge(targetDraft, -0.5)" />
                <NumberField
                  v-model="targetDraft"
                  :min="0"
                  min-exclusive
                  :max="maxTemp"
                  :decimals="1"
                  :suffix="unit"
                  density="compact"
                  :aria-label="t('control.target')"
                  class="target-input" />
                <v-btn :icon="mdiPlus" variant="tonal" :aria-label="t('control.target_plus', { k: 0.5 })" @click="targetDraft = nudge(targetDraft, 0.5)" />
              </div>
              <div class="text-caption text-medium-emphasis mt-1">{{ t("control.override_hint") }}</div>
              <div class="d-flex justify-end ga-2 mt-2">
                <v-btn variant="text" size="large" :prepend-icon="mdiClose" @click="targetEditing = false">{{ t("general.cancel") }}</v-btn>
                <v-btn color="primary" variant="flat" size="large" :prepend-icon="mdiCheck" :disabled="!canCommand || targetDraft == null" :loading="busy" @click="applyTarget">
                  {{ t("general.apply") }}
                </v-btn>
              </div>
            </div>
          </v-expand-transition>

          <v-divider class="my-4" />

          <!-- Leistung -->
          <div class="d-flex align-center">
            <div class="mr-auto">
              <div class="label">{{ t("control.fixed_output_label") }}</div>
              <div class="tabular font-weight-bold">{{ live.manualOverrideOutput != null ? `${live.manualOverrideOutput} %` : t("control.pid_auto") }}</div>
            </div>
            <v-btn v-if="outputDraft == null" variant="tonal" size="large" :disabled="!live.running || !canCommand" @click="startOutputEdit">{{ t("control.change") }}</v-btn>
          </div>
          <v-expand-transition>
            <div v-if="outputDraft != null" class="draft mt-2">
              <v-slider v-model="outputDraft" :min="0" :max="100" :step="5" thumb-label hide-details color="heat" :aria-label="t('control.fixed_output_label')">
                <template v-slot:append>
                  <span class="tabular font-weight-bold" style="min-width: 48px; text-align: right">{{ outputDraft }} %</span>
                </template>
              </v-slider>
              <div class="text-caption text-medium-emphasis mt-1">{{ t("control.override_output_hint") }}</div>
              <div class="d-flex justify-end ga-2 mt-2">
                <v-btn variant="text" size="large" :prepend-icon="mdiClose" @click="outputDraft = null">{{ t("general.cancel") }}</v-btn>
                <v-btn color="primary" variant="flat" size="large" :prepend-icon="mdiCheck" :disabled="!canCommand" :loading="busy" @click="applyOutput">{{ t("general.apply") }}</v-btn>
              </div>
            </div>
          </v-expand-transition>
        </v-card>
      </v-col>

      <!-- ============================================================ Rührwerk -->
      <v-col cols="12" md="6" order-lg="5">
        <v-card class="pa-4 h-100">
          <div class="d-flex align-center mb-1">
            <div class="text-subtitle-1 font-weight-bold mr-auto">{{ t("control.stir_control") }}</div>
            <v-chip size="small" :color="stirRunning ? 'success' : undefined" variant="tonal"><span class="dot mr-2" :class="{ pulse: stirRunning }" />{{ stirLabel }}</v-chip>
          </div>
          <div class="text-caption text-medium-emphasis mb-4">{{ t("control.stir_hint", { on: stirInterval[1] - stirInterval[0], cycle: stirMax ?? "–" }) }}</div>
          <v-range-slider
            v-model="stirInterval"
            :max="stirMax ?? 1"
            :min="0"
            :step="1"
            thumb-label
            hide-details
            :disabled="stirRunning || stirMax == null"
            class="mb-3"
            :aria-label="t('control.interval')" />
          <NumberField
            v-model="stirMax"
            :min="1"
            :max="60"
            integer
            :label="t('control.stir_cycle')"
            :suffix="t('general.unit_min')"
            density="compact"
            :disabled="stirRunning"
            class="mb-3"
            style="max-width: 220px" />
          <v-btn v-if="!stirRunning" block variant="tonal" size="large" color="success" :prepend-icon="mdiPlay" :disabled="!canCommand || live.stirStatus === 'Disabled' || stirMax == null" @click="startStir">
            {{ t("control.stir_start") }}
          </v-btn>
          <v-btn v-else block variant="tonal" size="large" :prepend-icon="mdiStop" :disabled="!canCommand" @click="stopStir">{{ t("control.stir_stop") }}</v-btn>
        </v-card>
      </v-col>
    </v-row>
  </div>
</template>

<style scoped>
.countdown {
  font-size: clamp(2rem, 7vw, 3rem);
  font-weight: 700;
  line-height: 1.05;
  letter-spacing: -0.02em;
}
.stale-value {
  opacity: 0.45;
  filter: grayscale(1);
}
.chart-box {
  height: 280px;
}
/* Handy: Ring kompakter, damit Restzeit und Stop ohne Scrollen sichtbar sind */
@media (max-width: 599px) {
  .cockpit :deep(.gauge) {
    max-width: 190px;
  }
  .cockpit :deep(.gauge .temp) {
    font-size: 2.4rem;
  }
  .chart-box {
    height: 220px;
  }
}
@media (min-width: 1280px) {
  .chart-box {
    height: 340px;
  }
}
.target-dot {
  display: inline-block;
  width: 10px;
  height: 4px;
  border-radius: 2px;
  background: rgb(var(--v-theme-target));
  vertical-align: middle;
  margin-right: 2px;
}
.target-input :deep(input) {
  text-align: center;
  font-size: 1.25rem;
  font-weight: 700;
  font-variant-numeric: tabular-nums;
}
.start-btn {
  font-size: 1.1rem;
}
.draft {
  background: rgba(var(--v-theme-on-surface), 0.04);
  border-radius: 12px;
  padding: 12px;
}
.confirm-box {
  border: 2px solid rgb(var(--v-theme-warning));
  border-radius: 14px;
  background: rgba(var(--v-theme-warning), 0.08);
}
.block-reason {
  padding: 8px 12px;
  border-radius: 10px;
  background: rgba(var(--v-theme-on-surface), 0.05);
}
.min-w-0 {
  min-width: 0;
}
.info-grid {
  display: grid;
  grid-template-columns: repeat(auto-fill, minmax(140px, 1fr));
  gap: 12px 24px;
}
.info-grid > div:last-child:nth-child(3) {
  grid-column: span 2;
}
/* Befehlsknöpfe: Pause/+5/Überspringen nebeneinander, Stop abgesetzt; Texte dürfen umbrechen */
.actions {
  display: flex;
  flex-wrap: wrap;
  gap: 8px;
  align-items: stretch;
}
.actions-main {
  display: flex;
  flex-wrap: wrap;
  gap: 8px;
  flex: 1 1 auto;
}
.actions .v-btn {
  min-height: 48px;
}
.actions :deep(.v-btn__content) {
  white-space: normal;
  line-height: 1.15;
}
.stop-btn {
  margin-left: auto;
  min-width: 140px;
}
@media (max-width: 599px) {
  .actions-main {
    display: grid;
    grid-template-columns: repeat(3, minmax(0, 1fr));
    width: 100%;
  }
  .actions-main .v-btn {
    height: auto !important;
    min-height: 64px;
    padding: 6px 4px !important;
    flex-direction: column;
    min-width: 0 !important;
  }
  .actions-main :deep(.v-btn__prepend) {
    margin-inline: 0 !important;
    margin-bottom: 2px;
  }
  .actions-main :deep(.v-btn__content) {
    font-size: 0.85rem;
    text-align: center;
  }
  .actions-main :deep(.v-btn) {
    display: flex;
  }
  .stop-btn {
    width: 100%;
    margin-left: 0;
    min-height: 56px;
  }
}
.touch {
  min-height: 44px;
}
.touch-chip {
  min-height: 44px;
  font-size: 0.875rem;
}
.touch-chip :deep(.v-chip__close) {
  width: 32px;
  height: 32px;
  margin-inline-start: 8px;
}
.range-toggle .v-btn {
  min-height: 44px;
  min-width: 56px;
}
.event-list {
  max-height: 320px;
  overflow-y: auto;
}
.text-warning-strong {
  color: rgb(var(--v-theme-warning-text, var(--v-theme-warning)));
}
.legend {
  display: flex;
  gap: 12px;
  opacity: 0.85;
}
.legend .sw {
  display: inline-block;
  width: 14px;
  height: 3px;
  border-radius: 2px;
  vertical-align: middle;
  margin-right: 5px;
}
.legend .sw.dashed {
  background: transparent;
  border-top: 2px dashed;
  height: 0;
}

/* Zeitleiste */
.tl-item {
  display: flex;
  gap: 12px;
  position: relative;
  padding-bottom: 14px;
}
.tl-item:not(:last-child)::before {
  content: "";
  position: absolute;
  left: 13px;
  top: 30px;
  bottom: 2px;
  width: 2px;
  background: rgba(var(--v-theme-on-surface), 0.1);
}
.tl-marker {
  width: 28px;
  height: 28px;
  flex: none;
  display: flex;
  align-items: center;
  justify-content: center;
}
.tl-num {
  width: 26px;
  height: 26px;
  border-radius: 50%;
  display: flex;
  align-items: center;
  justify-content: center;
  font-size: 0.8rem;
  font-weight: 700;
  border: 2px solid rgba(var(--v-theme-on-surface), 0.2);
}
.tl-body {
  flex: 1;
  min-width: 0;
  padding-top: 3px;
}
.tl-item.current .tl-num {
  background: rgb(var(--v-theme-primary));
  border-color: rgb(var(--v-theme-primary));
  color: #000;
  box-shadow: 0 0 0 4px rgba(var(--v-theme-primary), 0.2);
}
.tl-item.current .tl-body {
  color: rgb(var(--v-theme-primary-text, var(--v-theme-primary)));
}
.tl-item.done,
.tl-item.skipped {
  opacity: 0.55;
}
.tl-item.skipped .tl-body span:first-child {
  text-decoration: line-through;
}
</style>
