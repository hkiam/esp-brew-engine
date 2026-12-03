<script lang="ts" setup>
import NumberField from "@/components/NumberField.vue";
import { apiErrorText } from "@/helpers/apiErrors";
import { askConfirm } from "@/helpers/confirm";
import WebConn from "@/helpers/webConn";
import { useAppStore } from "@/store/app";
import { useLiveStore } from "@/store/live";
import { ITempSensor } from "@/interfaces/ITempSensor";
import { mdiDelete, mdiPalette, mdiPencil, mdiThermometerCheck } from "@mdi/js";
import { computed, inject, onBeforeUnmount, onMounted, ref, watch } from "vue";
import { useI18n } from "vue-i18n";
const { t, te } = useI18n({ useScope: "global" });
const live = useLiveStore();
const appStore = useAppStore();

const webConn = inject<WebConn>("webConn");

// Grenzen laut API-Vertrag (Kompensation in °C: corrected = (raw + a) * r)
const ABS_MIN = -10;
const ABS_MAX = 10;
const REL_MIN = 0.8;
const REL_MAX = 1.2;
// Mindestabstand der beiden Kalibrierpunkte (Rohwerte), sonst ist die Steigung zu ungenau
const MIN_POINT_DISTANCE_K = 20;
// Abfrageintervall der Rohwerte im Kalibrierdialog
const LIVE_INTERVAL_MS = 2000;
// Stabilitätsfenster: letzte 15 Messwerte (≈ 30 s)
const STABILITY_SAMPLES = 15;

const tempSensors = ref<Array<ITempSensor>>([]);

const tableHeaders = computed(() => [
  { title: t("tempSettings.id"), key: "id", align: "start" },
  { title: t("tempSettings.name"), key: "name", align: "start" },
  { title: t("tempSettings.color"), key: "color", align: "start" },
  { title: t("tempSettings.compensate_abs"), key: "compensateAbsolute", align: "start" },
  { title: t("tempSettings.compensate_rel"), key: "compensateRelative", align: "start" },
  { title: t("tempSettings.show"), key: "show", align: "end" },
  { title: t("tempSettings.use_for_control"), key: "useForControl", align: "end" },
  { title: t("tempSettings.connected"), key: "connected", align: "end" },
  { title: t("tempSettings.raw_temp"), key: "rawTemp", align: "end" },
  { title: `${t("tempSettings.last_temp")} (${appStore.tempUnit})`, key: "lastTemp", align: "end" },
  { title: t("tempSettings.actions"), key: "actions", align: "end", sortable: false },
] as Array<any>);

const loading = ref<boolean>(false);
const loaded = ref<boolean>(false);
const loadError = ref<string>("");
const saving = ref<boolean>(false);
const saveError = ref<string>("");
const dirty = ref<boolean>(false);

const alert = ref<string>("");
const alertType = ref<"error" | "success" | "warning" | "info">("info");

const snackbar = ref<boolean>(false);
const snackbarText = ref<string>("");

const fmt = (v: number | null | undefined, decimals = 2): string => (v == null || !Number.isFinite(v) ? "–" : v.toFixed(decimals));

// Firmware: compensateRelative 0 bedeutet "kein Faktor" (wie 1) – für die Anzeige/Validierung auf 1 normalisieren
const normalizeSensor = (s: ITempSensor): ITempSensor => ({
  ...s,
  compensateAbsolute: typeof s.compensateAbsolute === "number" && Number.isFinite(s.compensateAbsolute) ? s.compensateAbsolute : 0,
  compensateRelative: typeof s.compensateRelative === "number" && Number.isFinite(s.compensateRelative) && s.compensateRelative !== 0 ? s.compensateRelative : 1,
});

const fetchSensors = async (): Promise<{ sensors: Array<ITempSensor> | null; error: string }> => {
  const apiResult = await webConn?.doPostRequest({ command: "GetTempSettings", data: null });
  if (apiResult === undefined || apiResult.success === false || !Array.isArray(apiResult.data)) {
    return { sensors: null, error: apiErrorText(t, te, apiResult, "general.load_failed") };
  }
  return { sensors: (apiResult.data as Array<ITempSensor>).map(normalizeSensor), error: "" };
};

const getData = async () => {
  loading.value = true;
  loadError.value = "";
  try {
    const { sensors, error } = await fetchSensors();
    if (sensors == null) {
      loadError.value = error;
      return;
    }
    tempSensors.value = sensors;
    loaded.value = true;
    dirty.value = false;
  } finally {
    loading.value = false;
  }
};

const detectTempSensors = async () => {
  alert.value = t("tempSettings.msg_scan");
  alertType.value = "info";

  const apiResult = await webConn?.doPostRequest({ command: "DetectTempSensors", data: null }, 20000);

  alert.value = "";

  if (apiResult === undefined || apiResult.success === false) {
    alertType.value = "error";
    alert.value = apiErrorText(t, te, apiResult, "general.command_failed");
    return;
  }

  // nach erfolgreicher Suche neu laden
  getData();
};

onMounted(() => {
  getData();
});

// ------------------------------------------------------------------ Speichern
const sensorValid = (s: ITempSensor) =>
  Number.isFinite(s.compensateAbsolute) && s.compensateAbsolute >= ABS_MIN && s.compensateAbsolute <= ABS_MAX &&
  Number.isFinite(s.compensateRelative) && s.compensateRelative >= REL_MIN && s.compensateRelative <= REL_MAX;

const save = async (): Promise<boolean> => {
  if (saving.value || !loaded.value) {
    return false;
  }
  saveError.value = "";

  if (!tempSensors.value.every(sensorValid)) {
    saveError.value = t("general.invalid_input");
    return false;
  }

  saving.value = true;
  try {
    const result = await webConn?.doPostRequest({ command: "SaveTempSettings", data: tempSensors.value });
    if (result === undefined || !result.success) {
      saveError.value = apiErrorText(t, te, result, "general.save_failed");
      return false;
    }
    dirty.value = false;
    snackbarText.value = t("general.saved");
    snackbar.value = true;
    return true;
  } finally {
    saving.value = false;
  }
};

/*
 * Speichern per Knopf. Während eines Laufs erlaubt die Firmware SaveTempSettings (Rettungsweg: einen
 * ausgefallenen Regelfühler abwählen, damit der Lauf mit einem anderen Fühler weiterregeln kann);
 * hier nur mit ausdrücklicher Rückfrage, weil sich damit der Messwert der Regelung sofort ändert.
 */
const saveClicked = async () => {
  if (live.running) {
    const ok = await askConfirm({
      title: t("tempSettings.save_running_title"),
      text: t("tempSettings.save_running_text"),
      action: t("tempSettings.save_running_action"),
      color: "warning",
    });
    if (!ok) {
      return;
    }
  }
  await save();
};

// ------------------------------------------------------------------ Bearbeiten
interface IEditForm {
  name: string;
  show: boolean;
  useForControl: boolean;
  color: string;
  compensateAbsolute: number | null;
  compensateRelative: number | null;
}

const dialog = ref<boolean>(false);
const dialogDelete = ref<boolean>(false);
const editedId = ref<string>("");
const editForm = ref<IEditForm>({ name: "", show: false, useForControl: false, color: "#ffffff", compensateAbsolute: 0, compensateRelative: 1 });
const editFormRef = ref<any>(null);

const editItem = (item: ITempSensor) => {
  editedId.value = item.id;
  editForm.value = {
    name: item.name,
    show: item.show,
    useForControl: item.useForControl,
    color: item.color,
    compensateAbsolute: item.compensateAbsolute,
    compensateRelative: item.compensateRelative,
  };
  dialog.value = true;
};

const applyEdit = async () => {
  const validation = await editFormRef.value?.validate();
  const f = editForm.value;
  if ((validation != null && validation.valid === false) || f.compensateAbsolute == null || f.compensateRelative == null) {
    return;
  }
  const sensor = tempSensors.value.find((s) => s.id === editedId.value);
  if (sensor) {
    sensor.name = f.name;
    sensor.show = f.show;
    sensor.useForControl = f.useForControl;
    sensor.color = f.color;
    sensor.compensateAbsolute = f.compensateAbsolute;
    sensor.compensateRelative = f.compensateRelative;
    dirty.value = true;
  }
  dialog.value = false;
};

const openDeleteDialog = (item: ITempSensor) => {
  editedId.value = item.id;
  dialogDelete.value = true;
};

const deleteItemOk = () => {
  tempSensors.value = tempSensors.value.filter((s) => s.id !== editedId.value);
  dirty.value = true;
  dialogDelete.value = false;
};

// ------------------------------------------------------------------ Kalibrierung
/*
 * Geführte Zwei-Punkt-Kalibrierung in °C (Fühlerkompensation arbeitet laut Vertrag immer in °C,
 * auch wenn das Gerät °F anzeigt):
 *   corrected = (raw + a) * r
 * Aus (raw1 -> ref1) und (raw2 -> ref2):
 *   r = (ref2 - ref1) / (raw2 - raw1)
 *   a = ref1 / r - raw1
 * Ein-Punkt-Variante: r bleibt, a = ref1 / r - raw1.
 */
const calibDialog = ref<boolean>(false);
const calibSensorId = ref<string>("");
const calibStep = ref<number>(1);
const calibOnePoint = ref<boolean>(false);
const calibRef1 = ref<number | null>(0);
const calibRef2 = ref<number | null>(100);
const calibRaw1 = ref<number | null>(null);
const calibRaw2 = ref<number | null>(null);
const calibBoilFromSettings = ref<boolean>(false);
const liveError = ref<string>("");
const liveHistory = ref<Array<number>>([]);
const calibApplying = ref<boolean>(false);
let liveTimer: number | null = null;
let livePolling = false;

const calibSensor = computed(() => tempSensors.value.find((s) => s.id === calibSensorId.value) ?? null);
const liveRaw = computed<number | null>(() => {
  const v = calibSensor.value?.rawTemp;
  return typeof v === "number" && Number.isFinite(v) ? v : null;
});
// Schwankung der letzten ~30 s (max − min), erst ab 5 Werten aussagekräftig
const liveSpread = computed<number | null>(() => {
  if (liveHistory.value.length < 5) {
    return null;
  }
  return Math.max(...liveHistory.value) - Math.min(...liveHistory.value);
});

// nur Messwerte (rawTemp, lastTemp, connected) aktualisieren – ungespeicherte Änderungen bleiben erhalten
const pollLive = async () => {
  if (livePolling) {
    return;
  }
  livePolling = true;
  try {
    const { sensors, error } = await fetchSensors();
    if (sensors == null) {
      liveError.value = error;
      return;
    }
    liveError.value = "";
    sensors.forEach((fresh) => {
      const local = tempSensors.value.find((s) => s.id === fresh.id);
      if (local) {
        local.rawTemp = fresh.rawTemp ?? null;
        local.lastTemp = fresh.lastTemp;
        local.connected = fresh.connected;
      }
    });
    const raw = liveRaw.value;
    if (raw != null) {
      liveHistory.value = [...liveHistory.value, raw].slice(-STABILITY_SAMPLES);
    }
  } finally {
    livePolling = false;
  }
};

const stopLive = () => {
  if (liveTimer != null) {
    window.clearInterval(liveTimer);
    liveTimer = null;
  }
};

const startLive = () => {
  stopLive();
  pollLive();
  liveTimer = window.setInterval(pollLive, LIVE_INTERVAL_MS);
};

watch(calibDialog, (open) => {
  if (open) {
    startLive();
  } else {
    stopLive();
  }
});

onBeforeUnmount(() => {
  stopLive();
});

// Siedepunkt (°C) aus den Regelungseinstellungen als Referenz für Punkt 2
const loadBoilTemperature = async () => {
  calibBoilFromSettings.value = false;
  const apiResult = await webConn?.doPostRequest({ command: "GetPIDSettings", data: null });
  const v = apiResult?.success ? apiResult.data?.boilTemperature : null;
  if (typeof v === "number" && Number.isFinite(v)) {
    calibRef2.value = v;
    calibBoilFromSettings.value = true;
  } else {
    calibRef2.value = 100;
  }
};

const openCalibration = (item: ITempSensor) => {
  calibSensorId.value = item.id;
  calibStep.value = 1;
  calibOnePoint.value = false;
  calibRef1.value = 0;
  calibRef2.value = 100;
  calibRaw1.value = null;
  calibRaw2.value = null;
  liveHistory.value = [];
  liveError.value = "";
  saveError.value = "";
  calibDialog.value = true;
  loadBoilTemperature();
};

const takeRaw = (point: 1 | 2) => {
  if (liveRaw.value == null) {
    return;
  }
  if (point === 1) {
    calibRaw1.value = liveRaw.value;
  } else {
    calibRaw2.value = liveRaw.value;
  }
};

// Messwert eines Punkts übernommen: Stabilitätsfenster für den nächsten Punkt neu beginnen
watch(calibStep, () => {
  liveHistory.value = [];
});

interface ICalibResult {
  a: number;
  r: number;
  error: string;
}

const round = (v: number, decimals: number) => Math.round(v * 10 ** decimals) / 10 ** decimals;

const calibResult = computed<ICalibResult | null>(() => {
  const sensor = calibSensor.value;
  const raw1 = calibRaw1.value;
  const ref1 = calibRef1.value;
  if (sensor == null || raw1 == null || ref1 == null) {
    return null;
  }

  let r: number;
  let a: number;
  if (calibOnePoint.value) {
    r = sensor.compensateRelative;
    a = ref1 / r - raw1;
  } else {
    const raw2 = calibRaw2.value;
    const ref2 = calibRef2.value;
    if (raw2 == null || ref2 == null) {
      return null;
    }
    if (Math.abs(raw2 - raw1) < MIN_POINT_DISTANCE_K) {
      return { a: 0, r: 1, error: t("tempSettings.calib_err_too_close", { k: MIN_POINT_DISTANCE_K }) };
    }
    r = (ref2 - ref1) / (raw2 - raw1);
    a = ref1 / r - raw1;
  }

  // gespeicherte Genauigkeit: a auf 0,01 K, r auf 0,0001
  a = round(a, 2);
  r = round(r, 4);
  if (!Number.isFinite(a) || !Number.isFinite(r) || a < ABS_MIN || a > ABS_MAX || r < REL_MIN || r > REL_MAX) {
    return { a, r, error: t("tempSettings.calib_err_out_of_range", { a: fmt(a, 2), r: fmt(r, 4) }) };
  }
  return { a, r, error: "" };
});

// Vorher/Nachher je Messpunkt (alles °C)
const calibRows = computed(() => {
  const sensor = calibSensor.value;
  const res = calibResult.value;
  if (sensor == null || res == null || res.error) {
    return [];
  }
  const points: Array<{ label: string; raw: number; ref: number }> = [];
  if (calibRaw1.value != null && calibRef1.value != null) {
    points.push({ label: t("tempSettings.calib_point1"), raw: calibRaw1.value, ref: calibRef1.value });
  }
  if (!calibOnePoint.value && calibRaw2.value != null && calibRef2.value != null) {
    points.push({ label: t("tempSettings.calib_point2"), raw: calibRaw2.value, ref: calibRef2.value });
  }
  return points.map((p) => {
    const before = (p.raw + sensor.compensateAbsolute) * sensor.compensateRelative;
    const after = (p.raw + res.a) * res.r;
    return { ...p, before, after, errBefore: before - p.ref, errAfter: after - p.ref };
  });
});

const applyCalibration = async () => {
  const sensor = calibSensor.value;
  const res = calibResult.value;
  // Kalibrieren bleibt während eines Laufs gesperrt
  if (sensor == null || res == null || res.error || calibApplying.value || live.running) {
    return;
  }
  calibApplying.value = true;
  try {
    const oldA = sensor.compensateAbsolute;
    const oldR = sensor.compensateRelative;
    sensor.compensateAbsolute = res.a;
    sensor.compensateRelative = res.r;
    const ok = await save();
    if (ok) {
      calibDialog.value = false;
    } else {
      // nicht gespeichert: alten Stand wiederherstellen, Fehler steht im Dialog
      sensor.compensateAbsolute = oldA;
      sensor.compensateRelative = oldR;
    }
  } finally {
    calibApplying.value = false;
  }
};

const ref1Rule = { min: -5, max: 5 };
const ref2Rule = { min: 50, max: 110 };
</script>

<template>
  <v-container class="pa-0" fluid>
    <!-- Betriebssicherheit: die Firmware lehnt diese Aktionen während eines Laufs ab -->
    <!-- Lauf aktiv: Fühlersuche und Kalibrierung gesperrt, Speichern nur mit Rückfrage (Rettungsweg) -->
    <v-alert v-if="live.running" type="warning" class="mb-4">{{ t("tempSettings.running_hint") }}</v-alert>

    <v-alert v-if="loadError" type="error" class="mb-4" :title="t('general.load_failed')">
      <div>{{ loadError }}</div>
      <v-btn class="mt-3 touch-target" variant="outlined" :loading="loading" @click="getData">{{ t("settingsPage.reload") }}</v-btn>
    </v-alert>

    <v-alert :type="alertType" v-if="alert" class="mb-4" closable @click:close="alert = ''">{{ alert }}</v-alert>

    <v-alert v-if="saveError && !calibDialog" type="error" class="mb-4" closable :title="t('general.save_failed')" @click:close="saveError = ''">
      <div class="pre-line">{{ saveError }}</div>
    </v-alert>

    <v-alert type="info" variant="tonal" density="compact" class="mb-4">{{ t("tempSettings.celsius_note") }}</v-alert>

    <v-data-table :headers="tableHeaders" :items="tempSensors" :loading="loading" density="compact" item-value="id">
      <template v-slot:top>
        <v-toolbar density="compact" class="flex-wrap">
          <v-toolbar-title>{{ t('tempSettings.temp_sensors') }}</v-toolbar-title>
          <v-spacer />
          <v-btn color="primary" variant="tonal" class="mr-2 touch-target" :loading="loading" @click="getData()">
            {{ t('general.refresh') }}
          </v-btn>
          <v-btn color="primary" variant="tonal" class="mr-2 touch-target" :disabled="live.running" @click="detectTempSensors()">
            {{ t('tempSettings.detect') }}
          </v-btn>
        </v-toolbar>
      </template>
      <template v-slot:[`item.actions`]="{ item }">
        <div class="d-flex justify-end">
          <v-btn icon variant="text" :aria-label="t('tempSettings.calibrate_aria', { name: item.name })" :title="t('tempSettings.calibrate')"
            :disabled="live.running" @click="openCalibration(item)">
            <v-icon :icon="mdiThermometerCheck" />
          </v-btn>
          <v-btn icon variant="text" :aria-label="t('tempSettings.edit_aria', { name: item.name })" :title="t('general.edit')" @click="editItem(item)">
            <v-icon :icon="mdiPencil" />
          </v-btn>
          <v-btn icon variant="text" :aria-label="t('tempSettings.delete_aria', { name: item.name })" :title="t('general.delete')" @click="openDeleteDialog(item)">
            <v-icon :icon="mdiDelete" />
          </v-btn>
        </div>
      </template>
      <template v-slot:[`item.useForControl`]="{ item }">
        <v-checkbox-btn class="align-right justify-center" :model-value="item.useForControl" disabled :aria-label="t('tempSettings.use_for_control')" />
      </template>
      <template v-slot:[`item.show`]="{ item }">
        <v-checkbox-btn class="align-right justify-center" :model-value="item.show" disabled :aria-label="t('tempSettings.show')" />
      </template>
      <template v-slot:[`item.connected`]="{ item }">
        <v-checkbox-btn class="align-right justify-center" :model-value="item.connected" disabled :aria-label="t('tempSettings.connected')" />
      </template>
      <template v-slot:[`item.color`]="{ item }">
        <v-icon size="small" class="me-2" :icon="mdiPalette" :color="item.color" :aria-label="t('tempSettings.color')" />
      </template>
      <template v-slot:[`item.rawTemp`]="{ item }">
        {{ fmt(item.rawTemp, 2) }}
      </template>
      <template v-slot:[`item.compensateRelative`]="{ item }">
        {{ fmt(item.compensateRelative, 4) }}
      </template>
    </v-data-table>

    <v-alert v-if="dirty" type="info" variant="tonal" density="compact" class="mt-4">{{ t("tempSettings.unsaved_hint") }}</v-alert>

    <v-btn color="primary" variant="flat" class="mt-4 mr-2 touch-target" :loading="saving" :disabled="!loaded || saving" @click="saveClicked">
      {{ t('general.save') }}
    </v-btn>

    <!-- Bearbeiten: Änderungen erst mit "Übernehmen" in die Liste, gespeichert wird mit "Speichern" -->
    <v-dialog v-model="dialog" max-width="500px">
      <v-card>
        <v-toolbar density="compact" color="dialog-header">
          <v-toolbar-title>{{ t('general.edit') }}</v-toolbar-title>
        </v-toolbar>

        <v-card-text>
          <v-form ref="editFormRef" @submit.prevent>
            <v-text-field v-model="editForm.name" :label='t("tempSettings.name")' />
            <v-switch v-model="editForm.show" :label='t("tempSettings.show")' color="green" />
            <v-switch v-model="editForm.useForControl" :label='t("tempSettings.enabled")' color="red" />
            <v-color-picker v-model="editForm.color" hide-inputs :label='t("tempSettings.color")' class="mb-4" />
            <NumberField v-model="editForm.compensateAbsolute" :min="ABS_MIN" :max="ABS_MAX" :decimals="2" suffix="K"
              :label='t("tempSettings.compensate_abs")' :hint='t("tempSettings.compensate_abs_hint")' persistent-hint class="mb-4" />
            <NumberField v-model="editForm.compensateRelative" :min="REL_MIN" :max="REL_MAX" :decimals="4"
              :label='t("tempSettings.compensate_rel")' :hint='t("tempSettings.compensate_rel_hint")' persistent-hint />
          </v-form>
        </v-card-text>

        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" class="touch-target" @click="dialog = false">{{ t('general.cancel') }}</v-btn>
          <v-btn color="primary" variant="flat" class="touch-target" @click="applyEdit">{{ t('general.apply') }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-dialog v-model="dialogDelete" max-width="500px">
      <v-card>
        <v-card-title class="text-h5 text-wrap">{{ t('general.delete_message') }}</v-card-title>
        <v-card-actions>
          <v-spacer />
          <v-btn color="primary" variant="flat" class="touch-target" @click="dialogDelete = false">{{ t('general.cancel') }}</v-btn>
          <v-btn color="error" variant="text" class="touch-target" @click="deleteItemOk">{{ t('general.delete') }}</v-btn>
          <v-spacer />
        </v-card-actions>
      </v-card>
    </v-dialog>

    <!-- Geführte Kalibrierung (alle Werte in °C) -->
    <v-dialog v-model="calibDialog" max-width="680px" scrollable persistent>
      <v-card>
        <v-toolbar density="compact" color="dialog-header">
          <v-toolbar-title>{{ t('tempSettings.calib_title', { name: calibSensor?.name ?? '' }) }}</v-toolbar-title>
        </v-toolbar>

        <v-card-text>
          <v-alert type="info" variant="tonal" density="compact" class="mb-4">{{ t("tempSettings.calib_celsius_note") }}</v-alert>

          <!-- Live-Rohwert -->
          <div class="live-box mb-4" role="status" aria-live="polite">
            <div class="text-caption">{{ t("tempSettings.calib_live_raw") }}</div>
            <div class="text-h4">{{ liveRaw == null ? '–' : `${fmt(liveRaw, 2)} °C` }}</div>
            <div v-if="calibSensor" class="text-caption">
              {{ t("tempSettings.calib_current_comp", { a: fmt(calibSensor.compensateAbsolute, 2), r: fmt(calibSensor.compensateRelative, 4) }) }}
            </div>
            <div v-if="liveSpread != null" class="text-caption" :class="liveSpread > 0.2 ? 'text-warning' : 'text-success'">
              {{ t("tempSettings.calib_spread", { k: fmt(liveSpread, 2) }) }}
            </div>
          </div>
          <v-alert v-if="liveError" type="warning" density="compact" class="mb-4">{{ t("tempSettings.calib_live_error") }}: {{ liveError }}</v-alert>
          <v-alert v-else-if="calibSensor && !calibSensor.connected" type="warning" density="compact" class="mb-4">{{ t("tempSettings.calib_not_connected") }}</v-alert>
          <v-alert v-else-if="calibSensor && liveRaw == null" type="warning" density="compact" class="mb-4">{{ t("tempSettings.calib_no_raw") }}</v-alert>

          <v-switch v-if="calibStep === 1" v-model="calibOnePoint" color="primary" :label="t('tempSettings.calib_one_point')"
            :hint="t('tempSettings.calib_one_point_hint')" persistent-hint class="mb-4" />

          <!-- Schritt 1: Eiswasser -->
          <div v-if="calibStep === 1">
            <div class="section-title">{{ t("tempSettings.calib_step1_title") }}</div>
            <p class="text-body-2 mt-2">{{ t("tempSettings.calib_step1_text") }}</p>
            <NumberField v-model="calibRef1" :min="ref1Rule.min" :max="ref1Rule.max" :decimals="2" suffix="°C" class="mt-4"
              :label="t('tempSettings.calib_reference')" :hint="t('tempSettings.calib_ref1_hint')" persistent-hint />
            <div class="d-flex align-center flex-wrap mt-4">
              <v-btn color="primary" variant="tonal" class="touch-target mr-4" :disabled="liveRaw == null" @click="takeRaw(1)">
                {{ t("tempSettings.calib_take") }}
              </v-btn>
              <span v-if="calibRaw1 != null">{{ t("tempSettings.calib_taken", { v: fmt(calibRaw1, 2) }) }}</span>
            </div>
          </div>

          <!-- Schritt 2: kochendes Wasser -->
          <div v-if="calibStep === 2 && !calibOnePoint">
            <div class="section-title">{{ t("tempSettings.calib_step2_title") }}</div>
            <p class="text-body-2 mt-2">{{ t("tempSettings.calib_step2_text") }}</p>
            <NumberField v-model="calibRef2" :min="ref2Rule.min" :max="ref2Rule.max" :decimals="2" suffix="°C" class="mt-4"
              :label="t('tempSettings.calib_reference')"
              :hint="calibBoilFromSettings ? t('tempSettings.calib_ref2_hint') : t('tempSettings.calib_ref2_hint_default')" persistent-hint />
            <div class="d-flex align-center flex-wrap mt-4">
              <v-btn color="primary" variant="tonal" class="touch-target mr-4" :disabled="liveRaw == null" @click="takeRaw(2)">
                {{ t("tempSettings.calib_take") }}
              </v-btn>
              <span v-if="calibRaw2 != null">{{ t("tempSettings.calib_taken", { v: fmt(calibRaw2, 2) }) }}</span>
            </div>
          </div>

          <!-- Ergebnis -->
          <div v-if="calibStep === 3">
            <div class="section-title">{{ t("tempSettings.calib_result_title") }}</div>
            <v-alert v-if="calibResult == null" type="warning" class="mt-4">{{ t("tempSettings.calib_incomplete") }}</v-alert>
            <v-alert v-else-if="calibResult.error" type="error" class="mt-4">{{ calibResult.error }}</v-alert>
            <template v-else>
              <p class="mt-4">{{ t("tempSettings.calib_new_values", { a: fmt(calibResult.a, 2), r: fmt(calibResult.r, 4) }) }}</p>
              <v-table density="compact" class="mt-2">
                <thead>
                  <tr>
                    <th>{{ t("tempSettings.calib_col_point") }}</th>
                    <th class="text-end">{{ t("tempSettings.calib_col_raw") }}</th>
                    <th class="text-end">{{ t("tempSettings.calib_col_ref") }}</th>
                    <th class="text-end">{{ t("tempSettings.calib_col_before") }}</th>
                    <th class="text-end">{{ t("tempSettings.calib_col_after") }}</th>
                  </tr>
                </thead>
                <tbody>
                  <tr v-for="row in calibRows" :key="row.label">
                    <td>{{ row.label }}</td>
                    <td class="text-end">{{ fmt(row.raw, 2) }}</td>
                    <td class="text-end">{{ fmt(row.ref, 2) }}</td>
                    <td class="text-end">{{ fmt(row.before, 2) }} ({{ row.errBefore >= 0 ? '+' : '' }}{{ fmt(row.errBefore, 2) }})</td>
                    <td class="text-end">{{ fmt(row.after, 2) }} ({{ row.errAfter >= 0 ? '+' : '' }}{{ fmt(row.errAfter, 2) }})</td>
                  </tr>
                </tbody>
              </v-table>
              <p class="text-caption mt-2">{{ t("tempSettings.calib_apply_hint") }}</p>
            </template>
            <v-alert v-if="saveError" type="error" class="mt-4" :title="t('general.save_failed')">
              <div class="pre-line">{{ saveError }}</div>
            </v-alert>
            <v-alert v-if="live.running" type="warning" density="compact" class="mt-4">{{ t("tempSettings.calib_locked_running") }}</v-alert>
          </div>
        </v-card-text>

        <v-card-actions class="flex-wrap">
          <v-btn variant="text" class="touch-target" @click="calibDialog = false">{{ t("general.cancel") }}</v-btn>
          <v-spacer />
          <v-btn v-if="calibStep > 1" variant="outlined" class="touch-target" @click="calibStep = calibOnePoint ? 1 : calibStep - 1">
            {{ t("general.back") }}
          </v-btn>
          <v-btn v-if="calibStep === 1" color="primary" variant="flat" class="touch-target" :disabled="calibRaw1 == null || calibRef1 == null"
            @click="calibStep = calibOnePoint ? 3 : 2">
            {{ t("tempSettings.calib_next") }}
          </v-btn>
          <v-btn v-if="calibStep === 2" color="primary" variant="flat" class="touch-target" :disabled="calibRaw2 == null || calibRef2 == null" @click="calibStep = 3">
            {{ t("tempSettings.calib_next") }}
          </v-btn>
          <v-btn v-if="calibStep === 3" color="primary" variant="flat" class="touch-target" :loading="calibApplying"
            :disabled="calibResult == null || !!calibResult.error || live.running || calibApplying" @click="applyCalibration">
            {{ t("tempSettings.calib_apply") }}
          </v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-snackbar v-model="snackbar" color="success" :timeout="3000">
      {{ snackbarText }}
      <template v-slot:actions>
        <v-btn variant="text" class="touch-target" @click="snackbar = false">{{ t('general.close') }}</v-btn>
      </template>
    </v-snackbar>
  </v-container>
</template>

<style scoped>
.touch-target {
  min-height: 44px;
  min-width: 44px;
}

.pre-line {
  white-space: pre-line;
}

.live-box {
  border: 1px solid rgba(var(--v-border-color), var(--v-border-opacity));
  border-radius: 12px;
  padding: 12px 16px;
}
</style>
