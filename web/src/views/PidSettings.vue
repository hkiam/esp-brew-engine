<script lang="ts" setup>
import NumberField from "@/components/NumberField.vue";
import { apiErrorText } from "@/helpers/apiErrors";
import WebConn from "@/helpers/webConn";
import { IPidSettings } from "@/interfaces/IPidSettings";
import { useLiveStore } from "@/store/live";
import { inject, onMounted, ref, watch } from "vue";
import { useI18n } from "vue-i18n";
const { t, te } = useI18n({ useScope: "global" });
const live = useLiveStore();

const webConn = inject<WebConn>("webConn");

// Formularzustand: jedes Zahlenfeld ist entweder eine gültige Zahl oder null (leer/ungültig)
type PidForm = { [K in keyof IPidSettings]: number | null };

// Standardwerte laut API-Vertrag (docs/API.md), falls eine ältere Firmware die Felder nicht liefert
const CONTRACT_DEFAULTS = {
  boostOffsetK: 8,
  maxBoilMinutes: 150,
  maxRunHours: 6,
  maxOvertimeMinutes: 180,
  kettleVolumeL: 0,
  boilTemperature: 100,
  boilPower: 100,
} as const;

const pidSettings = ref<PidForm>({
  kP: null,
  kI: null,
  kD: null,
  boilkP: null,
  boilkI: null,
  boilkD: null,
  pidLoopTime: null,
  stepInterval: null,
  boostModeUntil: null,
  boostOffsetK: null,
  boilTemperature: null,
  boilPower: null,
  maxBoilMinutes: null,
  maxRunHours: null,
  maxOvertimeMinutes: null,
  kettleVolumeL: null,
});

// boostModeUntil (alt, Prozent) wird nicht mehr angezeigt, aber so mitgesendet, wie geladen
const loadedBoostModeUntil = ref<number>(85);

/*
 * Während ein Programm läuft, lehnt die Firmware Änderungen dieser Sicherheits-/Kochwerte ab
 * (code RUNNING). Die Felder sind dann gesperrt, und gesendet werden die geladenen Werte
 * (unverändert), damit die übrigen PID-Werte trotzdem gespeichert werden können.
 */
type RunLockedKey = "boilTemperature" | "maxBoilMinutes" | "maxRunHours" | "maxOvertimeMinutes";
const RUN_LOCKED: Array<RunLockedKey> = ["boilTemperature", "maxBoilMinutes", "maxRunHours", "maxOvertimeMinutes"];
const loadedLocked = ref<Record<RunLockedKey, number | null>>({ boilTemperature: null, maxBoilMinutes: null, maxRunHours: null, maxOvertimeMinutes: null });
// Lauf beginnt, während Änderungen offen sind: Anzeige sofort auf die geladenen Werte zurücksetzen
watch(
  () => live.running,
  (r) => {
    if (r && loaded.value) {
      RUN_LOCKED.forEach((k) => {
        pidSettings.value[k] = loadedLocked.value[k];
      });
    }
  },
);

const form = ref<any>(null);
const loading = ref<boolean>(false);
const loaded = ref<boolean>(false);
const loadError = ref<string>("");
const saveError = ref<string>("");
const saving = ref<boolean>(false);
// Felder, die die Firmware nicht geliefert hat (mit Vertrags-Standardwerten vorbelegt)
const missingFields = ref<Array<keyof typeof CONTRACT_DEFAULTS>>([]);
const FIELD_LABELS: Record<keyof typeof CONTRACT_DEFAULTS, string> = {
  boostOffsetK: "pidSettings.boost_offset",
  maxBoilMinutes: "pidSettings.max_boil_minutes",
  maxRunHours: "pidSettings.max_run_hours",
  maxOvertimeMinutes: "pidSettings.max_overtime_minutes",
  kettleVolumeL: "pidSettings.kettle_volume",
  boilTemperature: "pidSettings.boil_temperature",
  boilPower: "pidSettings.boil_power",
};

const snackbar = ref<boolean>(false);
const snackbarText = ref<string>("");

const num = (v: unknown): number | null => (typeof v === "number" && Number.isFinite(v) ? v : null);

const getData = async () => {
  loading.value = true;
  loadError.value = "";
  try {
    const apiResult = await webConn?.doPostRequest({ command: "GetPIDSettings", data: null });
    if (apiResult === undefined || apiResult.success === false || apiResult.data == null) {
      loadError.value = apiErrorText(t, te, apiResult, "general.load_failed");
      return;
    }

    const d = apiResult.data;
    const missing: Array<keyof typeof CONTRACT_DEFAULTS> = [];
    const withDefault = (key: keyof typeof CONTRACT_DEFAULTS): number => {
      const v = num(d[key]);
      if (v == null) {
        missing.push(key);
        return CONTRACT_DEFAULTS[key];
      }
      return v;
    };

    pidSettings.value = {
      kP: num(d.kP),
      kI: num(d.kI),
      kD: num(d.kD),
      boilkP: num(d.boilkP),
      boilkI: num(d.boilkI),
      boilkD: num(d.boilkD),
      pidLoopTime: num(d.pidLoopTime),
      stepInterval: num(d.stepInterval),
      boostModeUntil: num(d.boostModeUntil),
      boostOffsetK: withDefault("boostOffsetK"),
      boilTemperature: withDefault("boilTemperature"),
      boilPower: withDefault("boilPower"),
      maxBoilMinutes: withDefault("maxBoilMinutes"),
      maxRunHours: withDefault("maxRunHours"),
      maxOvertimeMinutes: withDefault("maxOvertimeMinutes"),
      kettleVolumeL: withDefault("kettleVolumeL"),
    };
    loadedBoostModeUntil.value = num(d.boostModeUntil) ?? 85;
    RUN_LOCKED.forEach((k) => {
      loadedLocked.value[k] = pidSettings.value[k];
    });
    missingFields.value = missing;
    loaded.value = true;
  } finally {
    loading.value = false;
  }
};

onMounted(() => {
  getData();
});

const save = async () => {
  if (saving.value || !loaded.value) {
    return;
  }
  saveError.value = "";

  // Lauf aktiv: gesperrte Felder auf die geladenen Werte zurücksetzen (nie geänderte Werte senden)
  const runningNow = live.running;
  if (runningNow) {
    RUN_LOCKED.forEach((k) => {
      pidSettings.value[k] = loadedLocked.value[k];
    });
  }

  const validation = await form.value?.validate();
  const s = pidSettings.value;
  // ohne gültige Zahl in jedem Feld wird nichts gesendet (nie 0 statt leer)
  const required: Array<keyof IPidSettings> = [
    "kP", "kI", "kD", "boilkP", "boilkI", "boilkD", "pidLoopTime", "stepInterval", "boostOffsetK",
    "boilTemperature", "boilPower", "maxBoilMinutes", "maxRunHours", "maxOvertimeMinutes", "kettleVolumeL",
  ];
  const incomplete = required.some((k) => s[k] == null);
  if ((validation != null && validation.valid === false) || incomplete) {
    saveError.value = t("general.invalid_input");
    return;
  }

  const data: IPidSettings = {
    kP: s.kP as number,
    kI: s.kI as number,
    kD: s.kD as number,
    boilkP: s.boilkP as number,
    boilkI: s.boilkI as number,
    boilkD: s.boilkD as number,
    pidLoopTime: s.pidLoopTime as number,
    stepInterval: s.stepInterval as number,
    boostModeUntil: loadedBoostModeUntil.value,
    boostOffsetK: s.boostOffsetK as number,
    boilTemperature: s.boilTemperature as number,
    boilPower: s.boilPower as number,
    maxBoilMinutes: s.maxBoilMinutes as number,
    maxRunHours: s.maxRunHours as number,
    maxOvertimeMinutes: s.maxOvertimeMinutes as number,
    kettleVolumeL: s.kettleVolumeL as number,
  };

  saving.value = true;
  try {
    const result = await webConn?.doPostRequest({ command: "SavePIDSettings", data });
    if (result === undefined || !result.success) {
      saveError.value = apiErrorText(t, te, result, "general.save_failed");
      return;
    }
    missingFields.value = [];
    if (!runningNow) {
      RUN_LOCKED.forEach((k) => {
        loadedLocked.value[k] = data[k];
      });
    }
    snackbarText.value = t("general.saved");
    snackbar.value = true;
  } finally {
    saving.value = false;
  }
};
</script>

<template>
  <v-container class="pa-0" fluid>
    <v-alert v-if="loadError" type="error" class="mb-4" :title="t('general.load_failed')">
      <div>{{ loadError }}</div>
      <v-btn class="mt-3 touch-target" variant="outlined" :loading="loading" @click="getData">{{ t("settingsPage.reload") }}</v-btn>
    </v-alert>

    <v-alert v-if="missingFields.length > 0" type="info" class="mb-4">
      {{ t("pidSettings.defaults_filled", { fields: missingFields.map((f) => t(FIELD_LABELS[f])).join(", ") }) }}
    </v-alert>

    <v-alert v-if="live.running" type="info" class="mb-4">{{ t("pidSettings.locked_while_running") }}</v-alert>

    <v-progress-linear v-if="loading && !loaded" indeterminate class="mb-4" />

    <v-form v-if="loaded" ref="form" @submit.prevent>

      <v-row>
        <v-col cols="12" md="6">
          <NumberField v-model="pidSettings.pidLoopTime" :min="5" :max="600" integer :label="t('pidSettings.pidLoopTime')"
            :hint="t('pidSettings.pidLoopTime_tooltip')" persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="6">
          <NumberField v-model="pidSettings.stepInterval" :min="10" :max="3600" integer :label="t('pidSettings.stepInterval')"
            :hint="t('pidSettings.stepInterval_tooltip')" persistent-hint />
        </v-col>
      </v-row>

      <div class="section-title">{{ t('pidSettings.mash') }}</div>

      <v-row class="mt-4 mb-2">
        <v-col cols="12" md="3">
          <NumberField v-model="pidSettings.kP" :min="0" :max="1000" :decimals="3" label="P" />
        </v-col>
        <v-col cols="12" md="3">
          <NumberField v-model="pidSettings.kI" :min="0" :max="1000" :decimals="3" label="I" />
        </v-col>
        <v-col cols="12" md="3">
          <NumberField v-model="pidSettings.kD" :min="0" :max="1000" :decimals="3" label="D" />
        </v-col>
      </v-row>

      <div class="section-title">{{ t('pidSettings.boil') }}</div>

      <v-row class="mt-4">
        <v-col cols="12">
          <p class="text-body-2">{{ t('pidSettings.boil_explanation') }}</p>
          <p class="text-body-2 mt-2">{{ t('pidSettings.boil_altitude') }}</p>
        </v-col>
      </v-row>

      <v-row class="mb-2">
        <v-col cols="12" md="3">
          <NumberField v-model="pidSettings.boilTemperature" :disabled="live.running" :min="80" :max="105" :decimals="1" :label="t('pidSettings.boil_temperature')"
            :hint="t('pidSettings.boil_temperature_hint')" persistent-hint />
        </v-col>
        <v-col cols="12" md="3">
          <NumberField v-model="pidSettings.boilPower" :min="10" :max="100" integer :label="t('pidSettings.boil_power')"
            :hint="t('pidSettings.boil_power_hint')" persistent-hint />
        </v-col>
      </v-row>

      <div class="text-body-2 mt-4">{{ t('pidSettings.boil_pid') }}</div>

      <v-row class="mt-2 mb-2">
        <v-col cols="12" md="3">
          <NumberField v-model="pidSettings.boilkP" :min="0" :max="1000" :decimals="3" label="P" />
        </v-col>
        <v-col cols="12" md="3">
          <NumberField v-model="pidSettings.boilkI" :min="0" :max="1000" :decimals="3" label="I" />
        </v-col>
        <v-col cols="12" md="3">
          <NumberField v-model="pidSettings.boilkD" :min="0" :max="1000" :decimals="3" label="D" />
        </v-col>
      </v-row>

      <div class="section-title">{{ t('pidSettings.boost') }}</div>

      <v-row class="mt-4 mb-2">
        <v-col cols="12" md="6">
          <NumberField v-model="pidSettings.boostOffsetK" :min="1" :max="30" integer :label="t('pidSettings.boost_offset')" suffix="K"
            :hint="t('pidSettings.boost_offset_hint')" persistent-hint />
        </v-col>
      </v-row>

      <div class="section-title">{{ t('pidSettings.kettle') }}</div>

      <v-row class="mt-4 mb-2">
        <v-col cols="12" md="6">
          <NumberField v-model="pidSettings.kettleVolumeL" :min="0" :max="500" :decimals="1" :label="t('pidSettings.kettle_volume')" suffix="l"
            :hint="t('pidSettings.kettle_volume_hint')" persistent-hint />
        </v-col>
      </v-row>

      <div class="section-title">{{ t('pidSettings.safety') }}</div>

      <v-row class="mt-4">
        <v-col cols="12">
          <p class="text-body-2">{{ t('pidSettings.safety_explanation') }}</p>
        </v-col>
      </v-row>

      <v-row class="mb-2">
        <v-col cols="12" md="4">
          <NumberField v-model="pidSettings.maxBoilMinutes" :disabled="live.running" :min="30" :max="600" integer :label="t('pidSettings.max_boil_minutes')" suffix="min"
            :hint="t('pidSettings.max_boil_minutes_hint')" persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <NumberField v-model="pidSettings.maxRunHours" :disabled="live.running" :min="1" :max="24" integer :label="t('pidSettings.max_run_hours')" suffix="h"
            :hint="t('pidSettings.max_run_hours_hint')" persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <NumberField v-model="pidSettings.maxOvertimeMinutes" :disabled="live.running" :min="10" :max="600" integer :label="t('pidSettings.max_overtime_minutes')" suffix="min"
            :hint="t('pidSettings.max_overtime_minutes_hint')" persistent-hint />
        </v-col>
      </v-row>

      <v-alert v-if="saveError" type="error" class="mt-4" closable :title="t('general.save_failed')" @click:close="saveError = ''">
        <div class="pre-line">{{ saveError }}</div>
      </v-alert>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn color="primary" variant="flat" class="mt-4 mr-2 touch-target" :loading="saving" :disabled="saving" @click="save"> {{ t('general.save') }} </v-btn>
        </v-col>
      </v-row>

    </v-form>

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
</style>
