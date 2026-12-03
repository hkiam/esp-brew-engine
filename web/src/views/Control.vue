<script lang="ts" setup>
/*
 * Brau-Cockpit.
 *
 * Sicherheitsregeln für diese Seite:
 *  - Kein Befehl wird implizit gesendet (kein Debounce, kein Senden beim Verlassen eines Felds).
 *    Entwürfe (Sollwert, Leistung) gehen erst mit "Übernehmen" raus.
 *  - Stop/Überspringen nur mit Bestätigung, die die Folgen nennt.
 *  - Während ein Befehl läuft, sind alle Befehlsknöpfe gesperrt (kein Doppelklick).
 *  - Bei Verbindungsverlust werden die Werte als veraltet markiert und Befehle gesperrt
 *    (Stop bleibt bedienbar, der Versuch schadet nicht).
 *  - Start ist ohne gültigen Messwert oder ohne Sollwert (manuell) nicht möglich.
 */
import TempGauge from "@/components/TempGauge.vue";
import BoostStatus from "@/enums/BoostStatus";
import TemperatureScale from "@/enums/TemperatureScale";
import { unlockAudio } from "@/helpers/alerts";
import WebConn, { connectionOk } from "@/helpers/webConn";
import type { IMashSchedule } from "@/interfaces/IMashSchedule";
import { useAppStore } from "@/store/app";
import { useLiveStore } from "@/store/live";
import {
  mdiAlertOctagon,
  mdiBellOutline,
  mdiBluetooth,
  mdiCheck,
  mdiCheckCircle,
  mdiClose,
  mdiFlagCheckered,
  mdiFlash,
  mdiMinus,
  mdiPause,
  mdiPlay,
  mdiPlus,
  mdiSkipNext,
  mdiStop,
  mdiThermometerAlert,
  mdiTimerPlusOutline,
} from "@mdi/js";
import { Chart as ChartJS, Filler, LineElement, LinearScale, PointElement, TimeScale, Tooltip } from "chart.js";
import "chartjs-adapter-dayjs-4";
import annotationPlugin from "chartjs-plugin-annotation";
import { computed, inject, onMounted, ref, watch } from "vue";
import { Line } from "vue-chartjs";
import { useI18n } from "vue-i18n";
import { useTheme } from "vuetify";

defineOptions({ name: "Control" });

const { t, te } = useI18n({ useScope: "global" });
const webConn = inject<WebConn>("webConn");
const appStore = useAppStore();
const live = useLiveStore();
const theme = useTheme();

ChartJS.register(Tooltip, PointElement, LineElement, TimeScale, LinearScale, Filler, annotationPlugin);

const isF = computed(() => appStore.temperatureScale === TemperatureScale.Fahrenheit);
const maxTemp = computed(() => (isF.value ? 230 : 110));
const unit = computed(() => appStore.tempUnit);
const round1 = (v: number) => Math.round(v * 10) / 10;
const clamp = (v: number, min: number, max: number) => Math.max(min, Math.min(max, v));

// ------------------------------------------------------------------ Befehle
const busy = ref(false);
const snackbar = ref(false);
const snackbarText = ref("");
const snackbarColor = ref("error");

const toast = (text: string, color = "success") => {
  snackbarText.value = text;
  snackbarColor.value = color;
  snackbar.value = true;
};

const canCommand = computed(() => !busy.value && connectionOk.value);

const send = async (command: string, data: any = null, okText?: string) => {
  if (busy.value) {
    return false;
  }
  busy.value = true;
  try {
    const r = await webConn!.doPostRequest({ command, data });
    if (!r.success) {
      toast(r.message || t("control.command_failed"), "error");
      return false;
    }
    if (okText) {
      toast(okText);
    }
    return true;
  } finally {
    busy.value = false;
    live.pollNow();
  }
};

// Bestätigungsdialog mit klaren Folgen
interface IConfirm {
  title: string;
  text: string;
  action: string;
  color: string;
  run: () => void;
}
const confirm = ref<IConfirm | null>(null);
const confirmOpen = ref(false);
const ask = (c: IConfirm) => {
  confirm.value = c;
  confirmOpen.value = true;
};
const confirmRun = () => {
  confirmOpen.value = false;
  confirm.value?.run();
};

// ------------------------------------------------------------------ Start (Plan oder manuell)
const mode = ref<"plan" | "manual">("plan");
const selectedSchedule = ref<IMashSchedule | null>(null);
const manualTarget = ref<number>(isF.value ? 149 : 65);

const scheduleMinutes = (s: IMashSchedule) => s.steps.reduce((sum, st) => sum + (st.stepTime || 0) + (st.time || 0), 0);
const formatMinutes = (m: number) => {
  const h = Math.floor(m / 60);
  const min = Math.round(m % 60);
  return h > 0 ? `${h} h ${String(min).padStart(2, "0")} min` : `${min} min`;
};
const scheduleSubtitle = (s: IMashSchedule) => `${t("control.steps_count", { n: s.steps.length }, s.steps.length)} · ${formatMinutes(scheduleMinutes(s))}`;

const startBlockReason = computed(() => {
  if (!connectionOk.value) {
    return t("control.block_offline");
  }
  if (live.sensorFault) {
    return t("control.block_sensor");
  }
  if (mode.value === "plan" && selectedSchedule.value == null) {
    return t("control.block_no_plan");
  }
  if (mode.value === "manual" && !(manualTarget.value > 0 && manualTarget.value <= maxTemp.value)) {
    return t("control.invalid_target", { max: maxTemp.value });
  }
  return null;
});

const start = async () => {
  unlockAudio();
  if (startBlockReason.value || busy.value) {
    return;
  }
  live.resetLog();
  if (mode.value === "manual") {
    // Sollwert zuerst setzen; schlägt das fehl, wird nicht gestartet
    if (!(await send("SetTemp", { targetTemp: round1(manualTarget.value) }))) {
      return;
    }
    await send("Start", { selectedMashSchedule: null });
  } else {
    await send("Start", { selectedMashSchedule: selectedSchedule.value?.name ?? null });
  }
};

const stop = () =>
  ask({
    title: t("control.stop_title"),
    text: t("control.confirm_stop"),
    action: t("control.stop_action"),
    color: "error",
    run: () => send("Stop", null, t("control.stopped")),
  });

const pauseResume = () => send(live.paused ? "Resume" : "Pause");
const extendStep = () => send("ExtendStep", { minutes: 5 }, t("control.extended", { min: 5 }));
const skipStep = () =>
  ask({
    title: t("control.skip_step"),
    text: t("control.confirm_skip", { name: live.currentStep?.name || t("control.this_step") }),
    action: t("control.skip_action"),
    color: "warning",
    run: () => send("SkipStep"),
  });

// ------------------------------------------------------------------ Eingreifen (Entwürfe, erst mit "Übernehmen")
const targetDraft = ref<number | null>(null);
const outputDraft = ref<number | null>(null);

const effectiveTarget = computed(() => live.manualOverrideTemperature ?? live.targetTemperature ?? null);

const startTargetEdit = () => {
  targetDraft.value = Math.round((effectiveTarget.value || (isF.value ? 149 : 65)) * 2) / 2;
};
const nudgeTarget = (d: number) => {
  if (targetDraft.value != null) {
    targetDraft.value = clamp(round1(targetDraft.value + d), 0, maxTemp.value);
  }
};
const applyTarget = async () => {
  if (targetDraft.value == null || !(targetDraft.value >= 0 && targetDraft.value <= maxTemp.value)) {
    toast(t("control.invalid_target", { max: maxTemp.value }), "error");
    return;
  }
  if (await send("SetTemp", { targetTemp: round1(targetDraft.value) }, t("control.target_applied"))) {
    targetDraft.value = null;
  }
};
const clearTarget = () => send("SetTemp", { targetTemp: null });

const startOutputEdit = () => {
  outputDraft.value = live.manualOverrideOutput ?? Math.round((live.outputPercent ?? 50) / 5) * 5;
};
const applyOutput = async () => {
  if (outputDraft.value == null || outputDraft.value < 0 || outputDraft.value > 100) {
    toast(t("control.invalid_output"), "error");
    return;
  }
  if (await send("SetOverrideOutput", { output: Math.round(outputDraft.value) }, t("control.output_applied"))) {
    outputDraft.value = null;
  }
};
const clearOutput = () => send("SetOverrideOutput", { output: null });

// Lauf zu Ende: offene Entwürfe verwerfen
watch(
  () => live.running,
  (r) => {
    if (!r) {
      targetDraft.value = null;
      outputDraft.value = null;
    }
  },
);

// ------------------------------------------------------------------ Rührwerk
const stirInterval = ref<Array<number>>([0, 3]);
const stirMax = ref<number>(6);
const stirRunning = computed(() => live.stirStatus === "Running");
const stirLabel = computed(() => {
  const key = `control.stir_${(live.stirStatus || "").toLowerCase()}`;
  return te(key) ? t(key) : live.stirStatus || "–";
});
const startStir = () => send("StartStir", { max: stirMax.value, intervalStart: stirInterval.value[0], intervalStop: stirInterval.value[1] });
const stopStir = () => send("StopStir");

// ------------------------------------------------------------------ Anzeige
const formatTemp = (v: number | null | undefined) => (v == null || !Number.isFinite(v) ? "–" : v.toFixed(1));
const formatDuration = (seconds: number) => {
  const s = Math.max(0, Math.round(seconds));
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const sec = s % 60;
  const mm = String(m).padStart(2, "0");
  const ss = String(sec).padStart(2, "0");
  return h > 0 ? `${h}:${mm}:${ss}` : `${mm}:${ss}`;
};
const formatClock = (epochSeconds: number) => new Date(epochSeconds * 1000 - live.serverOffsetMs).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });

const targetText = computed(() => (effectiveTarget.value && effectiveTarget.value > 0 ? `${formatTemp(effectiveTarget.value)} ${unit.value}` : "–"));

const delta = computed(() => {
  if (live.temperature == null || effectiveTarget.value == null || effectiveTarget.value <= 0) {
    return null;
  }
  return effectiveTarget.value - live.temperature;
});

const phaseLabel = computed(() => {
  if (live.paused) {
    return t("control.phase_paused");
  }
  if (live.sensorFault && live.running) {
    return t("control.phase_sensor_hold");
  }
  if (live.inOverTime) {
    return t("control.phase_overtime");
  }
  if (live.boostStatus === BoostStatus.Boost) {
    return t("control.phase_boost");
  }
  if (live.boostStatus === BoostStatus.Rest) {
    return t("control.phase_boost_rest");
  }
  if (live.boiling) {
    return t("control.boil_mode");
  }
  if (live.currentStep == null) {
    return live.running ? t("control.phase_manual") : "";
  }
  return live.currentStep.hold ? t("control.phase_hold") : t("control.phase_ramp");
});

const runningScheduleObj = computed(() => appStore.mashSchedules.find((s) => s.name === live.runningSchedule) ?? null);

// Fortschritt der aktuellen Rast (0–100)
const stepProgress = computed(() => {
  const cs = live.currentStep;
  if (cs == null || live.stepRemaining == null) {
    return 0;
  }
  const st = runningScheduleObj.value?.steps.slice().sort((a, b) => a.index - b.index)[cs.index];
  const total = st ? ((st.stepTime || 0) + (st.time || 0)) * 60 : 0;
  if (total <= 0) {
    return 0;
  }
  return clamp(100 - (live.stepRemaining / total) * 100, 0, 100);
});

const notificationRemaining = computed(() => (live.nextNotification == null ? null : live.nextNotification.time - live.serverNow / 1000));

const faultKeys: Record<string, string> = {
  Overtemperature: "control.fault_overtemp",
  "No temperature rise at full power (sensor outside kettle or kettle empty?)": "control.fault_no_rise",
  "Temperature rising without heating (relay stuck?)": "control.fault_stuck",
  "Control tasks could not be started (out of memory?)": "control.fault_tasks",
};
const faultText = computed(() => (live.fault == null ? "" : faultKeys[live.fault] ? t(faultKeys[live.fault]) : live.fault));

const bleLabel = computed(() => {
  const b = live.ble;
  if (b == null || !b.enabled || (b.connections === 0 && !b.sessionActive)) {
    return null;
  }
  const phaseKey = `control.ble_phase_${b.phase}`;
  const phase = te(phaseKey) ? t(phaseKey) : b.phase;
  return `${b.connections > 0 ? t("control.ble_connected") : t("control.ble_disconnected")} · ${phase}`;
});

const statusLabel = computed(() => {
  if (live.paused) {
    return t("control.pause");
  }
  if (live.sensorFault && !live.running) {
    return t("control.sensor_short");
  }
  const key = `control.status_${(live.status ?? "").toLowerCase()}`;
  return te(key) ? t(key) : live.status || "–";
});

// ------------------------------------------------------------------ Zeitleiste der Rasten
const timelineSchedule = computed<IMashSchedule | null>(() => {
  if (live.running) {
    return runningScheduleObj.value;
  }
  return mode.value === "plan" ? selectedSchedule.value : null;
});
const timeline = computed(() => {
  const s = timelineSchedule.value;
  if (s == null) {
    return [];
  }
  const cur = live.running && live.currentStep ? live.currentStep.index : -1;
  return [...s.steps]
    .sort((a, b) => a.index - b.index)
    .map((st, i) => ({ ...st, state: !live.running ? "upcoming" : i < cur ? "done" : i === cur ? "current" : "upcoming" }));
});
const upcomingNotifications = computed(() => {
  if (live.running) {
    const now = live.serverNow / 1000;
    return live.notifications
      .filter((n) => !n.done && n.timePoint >= now - 5)
      .sort((a, b) => a.timePoint - b.timePoint)
      .map((n) => ({ name: n.name, when: formatClock(n.timePoint) }));
  }
  return (timelineSchedule.value?.notifications ?? []).map((n) => ({ name: n.name, when: `+${n.timeFromStart} min` }));
});

// ------------------------------------------------------------------ Diagramm
const range = ref<"30" | "120" | "all">("120");
const colors = computed(() => {
  const c = theme.current.value.colors as Record<string, string>;
  const dark = theme.current.value.dark;
  return {
    actual: c.primary,
    target: c.target ?? c.secondary,
    text: dark ? "rgba(255,255,255,0.6)" : "rgba(0,0,0,0.6)",
    grid: dark ? "rgba(255,255,255,0.06)" : "rgba(0,0,0,0.07)",
    now: dark ? "rgba(255,255,255,0.3)" : "rgba(0,0,0,0.3)",
    note: c.info,
  };
});

const hexA = (hex: string, a: number) => {
  const h = hex.replace("#", "");
  const n = parseInt(h.length === 3 ? h.replace(/(.)/g, "$1$1") : h.slice(0, 6), 16);
  return `rgba(${(n >> 16) & 255},${(n >> 8) & 255},${n & 255},${a})`;
};

// Vorschau des gewählten Plans beginnt "jetzt" (wird beim Wechsel neu gesetzt)
const previewStart = ref(Math.floor(Date.now() / 1000));
watch([selectedSchedule, mode], () => {
  previewStart.value = Math.floor(live.serverNow / 1000);
});
const showPreview = computed(() => !live.running && mode.value === "plan" && selectedSchedule.value != null);

const chartData = computed<any>(() => {
  const real = live.tempLog.map((p) => ({ x: p.time * 1000, y: p.temp }));
  if (live.temperature != null && connectionOk.value) {
    real.push({ x: live.serverNow, y: live.temperature });
  }

  const sched: Array<{ x: number; y: number | null }> = [];
  if (live.running && live.executionSteps.length > 0) {
    live.executionSteps.forEach((s) => sched.push({ x: s.time * 1000, y: s.temperature }));
  } else if (showPreview.value && selectedSchedule.value) {
    let tp = previewStart.value;
    sched.push({ x: tp * 1000, y: live.temperature ?? null });
    [...selectedSchedule.value.steps]
      .sort((a, b) => a.index - b.index)
      .forEach((st) => {
        tp += st.stepTime * 60;
        sched.push({ x: tp * 1000, y: st.temperature });
        tp += st.time * 60;
        sched.push({ x: tp * 1000, y: st.temperature });
      });
  } else if (live.running && effectiveTarget.value) {
    // manueller Lauf: Sollwert als Linie
    const from = live.tempLog.length ? live.tempLog[0].time * 1000 : live.serverNow - 60000;
    sched.push({ x: from, y: effectiveTarget.value }, { x: live.serverNow + 600000, y: effectiveTarget.value });
  }

  return {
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
        tension: 0.2,
      },
    ],
  };
});

const chartOptions = computed<any>(() => {
  const c = colors.value;
  const now = live.serverNow;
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

  const notes = live.running
    ? live.notifications.map((n) => ({ name: n.name, x: n.timePoint * 1000 }))
    : showPreview.value && selectedSchedule.value
      ? selectedSchedule.value.notifications.map((n) => ({ name: n.name, x: (previewStart.value + n.timeFromStart * 60) * 1000 }))
      : [];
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

  return {
    responsive: true,
    maintainAspectRatio: false,
    animation: false,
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
      tooltip: { callbacks: { label: (ctx: any) => `${ctx.dataset.label}: ${ctx.parsed.y == null ? "–" : ctx.parsed.y.toFixed(1)} ${unit.value}` } },
      annotation: { annotations },
    },
  };
});

onMounted(() => {
  previewStart.value = Math.floor(live.serverNow / 1000);
});
</script>

<template>
  <div class="cockpit">
    <!-- ============================================================ Alarme -->
    <v-alert v-if="live.fault" type="error" variant="flat" class="mb-3" :icon="mdiAlertOctagon" :title="t('control.fault_title')">
      {{ faultText }}
      <div class="text-body-2 mt-1">{{ t("control.fault_restart_hint") }}</div>
    </v-alert>
    <v-alert v-if="live.sensorFault" :type="live.running ? 'error' : 'warning'" class="mb-3" :icon="mdiThermometerAlert" :title="t('control.sensor_fault_title')">
      {{ live.running ? t("control.sensor_fault_running") : t("control.sensor_fault_idle") }}
    </v-alert>

    <v-row dense>
      <!-- ============================================================ Messwerte -->
      <v-col cols="12" md="5" lg="4">
        <v-card class="h-100 pa-4 d-flex flex-column">
          <div class="d-flex align-center">
            <v-chip :color="live.tone === 'idle' ? undefined : live.tone" variant="tonal" size="small">
              <span class="dot mr-2" :class="{ pulse: live.running && !live.paused }" />{{ statusLabel }}
            </v-chip>
            <v-spacer />
            <v-chip v-if="bleLabel" :prepend-icon="mdiBluetooth" size="small" variant="text" class="text-medium-emphasis">{{ bleLabel }}</v-chip>
          </div>

          <TempGauge :temp="live.temperature" :target="effectiveTarget" :unit="unit" :min="isF ? 50 : 10" :max="isF ? 220 : 105" :stale="!connectionOk" class="my-2">
            <div class="text-body-2 text-medium-emphasis mt-1 tabular"><span class="target-dot" /> {{ t("control.target") }} {{ targetText }}</div>
            <div v-if="delta != null && live.running && Math.abs(delta) >= 0.2" class="text-caption text-medium-emphasis tabular">
              {{ delta > 0 ? t("control.delta_below", { k: delta.toFixed(1) }) : t("control.delta_above", { k: (-delta).toFixed(1) }) }}
            </div>
            <div v-if="!connectionOk" class="text-caption text-error">{{ t("control.stale") }}</div>
          </TempGauge>

          <div class="mt-auto">
            <div class="d-flex align-center mb-1">
              <v-icon :icon="mdiFlash" size="16" class="mr-1" color="heat" />
              <span class="label">{{ t("control.output") }}</span>
              <v-spacer />
              <span class="tabular font-weight-bold">{{ live.outputPercent ?? "–" }} %</span>
            </div>
            <v-progress-linear :model-value="live.outputPercent ?? 0" color="heat" height="10" rounded bg-opacity="0.12" />
            <div v-if="live.manualOverrideTemperature != null || live.manualOverrideOutput != null || live.boiling" class="d-flex flex-wrap ga-2 mt-3">
              <v-chip v-if="live.manualOverrideTemperature != null" size="small" color="warning" variant="tonal" closable :disabled="!canCommand" @click:close="clearTarget">
                {{ t("control.overridden") }} {{ formatTemp(live.manualOverrideTemperature) }} {{ unit }}
              </v-chip>
              <v-chip v-if="live.manualOverrideOutput != null" size="small" color="warning" variant="tonal" closable :disabled="!canCommand" @click:close="clearOutput">
                {{ t("control.fixed_output", { pct: live.manualOverrideOutput }) }}
              </v-chip>
              <v-chip v-if="live.boiling" size="small" color="heat" variant="tonal">{{ t("control.boil_mode") }}</v-chip>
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
              <div class="text-body-2 text-medium-emphasis">{{ phaseLabel }}</div>
            </div>
            <div v-if="live.currentStep" class="text-right ml-4">
              <div class="label">{{ live.inOverTime ? t("control.waiting_for_temp") : t("control.step_remaining") }}</div>
              <div class="countdown tabular">{{ !live.inOverTime && live.stepRemaining != null ? formatDuration(live.stepRemaining) : "–" }}</div>
            </div>
          </div>

          <v-progress-linear v-if="live.currentStep" :model-value="stepProgress" color="primary" height="6" rounded class="my-3" :indeterminate="live.inOverTime" />

          <div class="info-grid my-2">
            <div v-if="live.currentStep">
              <div class="label">{{ t("control.step_target") }}</div>
              <div class="text-h6 tabular">{{ formatTemp(live.currentStep.target) }} {{ unit }}</div>
            </div>
            <div v-if="live.currentStep">
              <div class="label">{{ t("control.program_end") }}</div>
              <div class="text-h6 tabular"><v-icon :icon="mdiFlagCheckered" size="18" class="mr-1" />{{ formatClock(live.currentStep.programEndTime) }}</div>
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
          <div class="d-flex flex-wrap ga-2 mt-3 actions">
            <v-btn
              v-if="live.currentStep"
              :prepend-icon="live.paused ? mdiPlay : mdiPause"
              :color="live.paused ? 'primary' : undefined"
              :variant="live.paused ? 'flat' : 'tonal'"
              :disabled="!canCommand"
              size="large"
              @click="pauseResume">
              {{ live.paused ? t("control.resume") : t("control.pause") }}
            </v-btn>
            <v-btn v-if="live.currentStep" :prepend-icon="mdiTimerPlusOutline" variant="tonal" :disabled="!canCommand" size="large" @click="extendStep">+5 min</v-btn>
            <v-btn v-if="live.currentStep" :prepend-icon="mdiSkipNext" variant="tonal" :disabled="!canCommand" size="large" @click="skipStep">{{ t("control.skip_step") }}</v-btn>
            <v-spacer class="d-none d-sm-block" />
            <!-- Stop: bewusst abgesetzt, immer bedienbar (auch offline ein Versuch), mit Rückfrage -->
            <v-btn :prepend-icon="mdiStop" color="error" variant="tonal" size="large" class="stop-btn" :disabled="busy" @click="stop">{{ t("control.stop") }}</v-btn>
          </div>
        </v-card>

        <!-- Start -->
        <v-card v-else class="h-100 pa-4 d-flex flex-column">
          <div class="d-flex align-center mb-4 flex-wrap ga-2">
            <div class="text-h6 font-weight-bold mr-auto">{{ live.status === "Finished" ? t("control.finished_title") : t("control.start_title") }}</div>
            <v-btn-toggle v-model="mode" mandatory density="comfortable" variant="outlined" divided rounded="lg" color="primary">
              <v-btn value="plan">{{ t("control.mode_plan") }}</v-btn>
              <v-btn value="manual">{{ t("control.mode_manual") }}</v-btn>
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
            <div v-if="selectedSchedule" class="text-body-2 text-medium-emphasis mt-2">
              {{ scheduleSubtitle(selectedSchedule) }} · {{ t("control.plan_end_at", { time: formatClock(Math.floor(live.serverNow / 1000) + scheduleMinutes(selectedSchedule) * 60) }) }}
            </div>
            <div v-else-if="appStore.mashSchedules.length === 0" class="text-body-2 text-medium-emphasis mt-2">
              <router-link to="/mashschedules">{{ t("control.create_schedule") }}</router-link>
            </div>
          </template>

          <template v-else>
            <div class="label mb-2">{{ t("control.hold_target") }}</div>
            <div class="d-flex align-center ga-2">
              <v-btn :icon="mdiMinus" variant="tonal" size="large" :aria-label="'-1'" @click="manualTarget = clamp(round1(manualTarget - 1), 0, maxTemp)" />
              <v-text-field v-model.number="manualTarget" type="number" inputmode="decimal" :suffix="unit" hide-details class="target-input" :min="0" :max="maxTemp" step="0.5" />
              <v-btn :icon="mdiPlus" variant="tonal" size="large" :aria-label="'+1'" @click="manualTarget = clamp(round1(manualTarget + 1), 0, maxTemp)" />
            </div>
            <div class="text-body-2 text-medium-emphasis mt-2">{{ t("control.manual_hint") }}</div>
          </template>

          <v-spacer />
          <div class="mt-5 flex-grow-0">
            <v-btn color="primary" variant="flat" size="x-large" block class="start-btn" :prepend-icon="mdiPlay" :loading="busy" :disabled="!!startBlockReason || busy" @click="start">
              {{ t("control.start") }}
            </v-btn>
            <div v-if="startBlockReason" class="text-body-2 text-center mt-2 text-medium-emphasis">{{ startBlockReason }}</div>
          </div>
        </v-card>
      </v-col>

      <!-- ============================================================ Rasten -->
      <v-col v-if="timeline.length" cols="12" lg="4" order-lg="2">
        <v-card class="pa-4 h-100">
          <div class="text-subtitle-1 font-weight-bold mb-3">{{ t("control.steps") }}</div>
          <div class="timeline">
            <div v-for="(st, i) in timeline" :key="i" class="tl-item" :class="st.state">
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
                  <template v-if="st.stepTime > 0">{{ t("control.ramp_min", { n: st.stepTime }) }} · </template>{{ t("control.hold_min", { n: st.time }) }}
                </div>
              </div>
            </div>
          </div>
          <template v-if="upcomingNotifications.length">
            <div class="label mt-2 mb-2">{{ t("control.notifications") }}</div>
            <div v-for="(n, i) in upcomingNotifications.slice(0, 5)" :key="`n${i}`" class="d-flex align-center text-body-2 mb-1">
              <v-icon :icon="mdiBellOutline" size="16" class="mr-2 text-medium-emphasis" />
              <span class="text-truncate mr-auto">{{ n.name }}</span>
              <span class="tabular text-medium-emphasis ml-2">{{ n.when }}</span>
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
            <v-btn-toggle v-model="range" mandatory density="compact" variant="outlined" divided rounded="lg">
              <v-btn value="30" size="small">30 min</v-btn>
              <v-btn value="120" size="small">2 h</v-btn>
              <v-btn value="all" size="small">{{ t("control.range_all") }}</v-btn>
            </v-btn-toggle>
          </div>
          <div class="chart-box">
            <Line :options="chartOptions" :data="chartData" />
          </div>
        </v-card>
      </v-col>

      <!-- ============================================================ Eingreifen -->
      <v-col cols="12" md="6" order-lg="3">
        <v-card class="pa-4 h-100">
          <div class="text-subtitle-1 font-weight-bold">{{ t("control.intervene") }}</div>
          <div class="text-caption text-medium-emphasis mb-3">{{ live.running ? t("control.intervene_hint") : t("control.intervene_idle") }}</div>

          <!-- Sollwert -->
          <div class="d-flex align-center">
            <div class="mr-auto">
              <div class="label">{{ t("control.target") }}</div>
              <div class="tabular font-weight-bold">{{ targetText }}</div>
            </div>
            <v-btn v-if="targetDraft == null" variant="tonal" :disabled="!live.running || !canCommand" @click="startTargetEdit">{{ t("control.change") }}</v-btn>
          </div>
          <v-expand-transition>
            <div v-if="targetDraft != null" class="draft mt-2">
              <div class="d-flex align-center ga-2">
                <v-btn :icon="mdiMinus" variant="tonal" @click="nudgeTarget(-0.5)" />
                <v-text-field v-model.number="targetDraft" type="number" inputmode="decimal" :suffix="unit" hide-details density="compact" class="target-input" step="0.5" />
                <v-btn :icon="mdiPlus" variant="tonal" @click="nudgeTarget(0.5)" />
              </div>
              <div class="text-caption text-medium-emphasis mt-1">{{ t("control.override_hint") }}</div>
              <div class="d-flex justify-end ga-2 mt-2">
                <v-btn variant="text" :prepend-icon="mdiClose" @click="targetDraft = null">{{ t("general.cancel") }}</v-btn>
                <v-btn color="primary" variant="flat" :prepend-icon="mdiCheck" :disabled="!canCommand" :loading="busy" @click="applyTarget">{{ t("general.apply") }}</v-btn>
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
            <v-btn v-if="outputDraft == null" variant="tonal" :disabled="!live.running || !canCommand" @click="startOutputEdit">{{ t("control.change") }}</v-btn>
          </div>
          <v-expand-transition>
            <div v-if="outputDraft != null" class="draft mt-2">
              <v-slider v-model="outputDraft" :min="0" :max="100" :step="5" thumb-label hide-details color="heat">
                <template v-slot:append>
                  <span class="tabular font-weight-bold" style="min-width: 48px; text-align: right">{{ outputDraft }} %</span>
                </template>
              </v-slider>
              <div class="text-caption text-medium-emphasis mt-1">{{ t("control.override_output_hint") }}</div>
              <div class="d-flex justify-end ga-2 mt-2">
                <v-btn variant="text" :prepend-icon="mdiClose" @click="outputDraft = null">{{ t("general.cancel") }}</v-btn>
                <v-btn color="primary" variant="flat" :prepend-icon="mdiCheck" :disabled="!canCommand" :loading="busy" @click="applyOutput">{{ t("general.apply") }}</v-btn>
              </div>
            </div>
          </v-expand-transition>
        </v-card>
      </v-col>

      <!-- ============================================================ Rührwerk -->
      <v-col cols="12" md="6" order-lg="4">
        <v-card class="pa-4 h-100">
          <div class="d-flex align-center mb-1">
            <div class="text-subtitle-1 font-weight-bold mr-auto">{{ t("control.stir_control") }}</div>
            <v-chip size="small" :color="stirRunning ? 'success' : undefined" variant="tonal"><span class="dot mr-2" :class="{ pulse: stirRunning }" />{{ stirLabel }}</v-chip>
          </div>
          <div class="text-caption text-medium-emphasis mb-4">{{ t("control.stir_hint", { on: stirInterval[1] - stirInterval[0], cycle: stirMax }) }}</div>
          <v-range-slider v-model="stirInterval" :max="stirMax" :min="0" :step="1" thumb-label hide-details :disabled="stirRunning" class="mb-3">
            <template v-slot:append>
              <v-text-field v-model.number="stirMax" type="number" hide-details density="compact" style="width: 100px" suffix="min" :disabled="stirRunning" :min="1" :max="60" />
            </template>
          </v-range-slider>
          <v-btn v-if="!stirRunning" block variant="tonal" color="success" :prepend-icon="mdiPlay" :disabled="!canCommand || live.stirStatus === 'Disabled'" @click="startStir">{{ t("control.stir_start") }}</v-btn>
          <v-btn v-else block variant="tonal" :prepend-icon="mdiStop" :disabled="!canCommand" @click="stopStir">{{ t("control.stir_stop") }}</v-btn>
        </v-card>
      </v-col>
    </v-row>

    <!-- ============================================================ Dialoge -->
    <v-dialog v-model="confirmOpen" max-width="440">
      <v-card v-if="confirm" class="pa-2">
        <v-card-title class="text-h6 text-wrap">{{ confirm.title }}</v-card-title>
        <v-card-text class="text-body-1">{{ confirm.text }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" size="large" @click="confirmOpen = false">{{ t("general.cancel") }}</v-btn>
          <v-btn :color="confirm.color" variant="flat" size="large" @click="confirmRun">{{ confirm.action }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-snackbar v-model="snackbar" :color="snackbarColor" :timeout="snackbarColor === 'error' ? 8000 : 3000">
      {{ snackbarText }}
      <template v-slot:actions>
        <v-btn variant="text" @click="snackbar = false">{{ t("general.close") }}</v-btn>
      </template>
    </v-snackbar>
  </div>
</template>

<style scoped>
.countdown {
  font-size: clamp(2rem, 7vw, 3rem);
  font-weight: 700;
  line-height: 1.05;
  letter-spacing: -0.02em;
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
@media (max-width: 599px) {
  .actions .v-btn {
    flex: 1 1 calc(50% - 8px);
  }
  .actions .stop-btn {
    flex-basis: 100%;
    margin-top: 8px;
  }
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
  color: rgb(var(--v-theme-primary));
}
.tl-item.done {
  opacity: 0.55;
}
</style>
