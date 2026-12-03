<script lang="ts" setup>
import NumberField from "@/components/NumberField.vue";
import { apiErrorText } from "@/helpers/apiErrors";
import WebConn, { clearStoredPin, storePin } from "@/helpers/webConn";
import { useAppStore } from "@/store/app";
import { useLiveStore } from "@/store/live";
import { ISystemSettings } from "@/interfaces/ISystemSettings";
import { mdiEye, mdiEyeOutline } from "@mdi/js";
import { computed, inject, onMounted, ref, watch } from "vue";
import { useI18n } from "vue-i18n";
const { t, te } = useI18n({ useScope: "global" });
const live = useLiveStore();
const appStore = useAppStore();

const webConn = inject<WebConn>("webConn");

// Platzhalter laut API-Vertrag: PIN unverändert lassen
const PIN_UNCHANGED = "********";
const PIN_PATTERN = /^\d{4,8}$/;

// Zahlenfelder des Formulars: gültige Zahl oder null (leer/ungültig)
type PinKey = "onewirePin" | "displaySclPin" | "displaySdaPin" | "displayAddress" | "stirPin" | "stirButtonPin" | "scheduleButtonPin" | "nextScheduleButtonPin" | "buzzerPin" | "buzzerTime";
const NUMBER_KEYS: Array<PinKey> = ["onewirePin", "displaySclPin", "displaySdaPin", "displayAddress", "stirPin", "stirButtonPin", "scheduleButtonPin", "nextScheduleButtonPin", "buzzerPin", "buzzerTime"];
type SystemForm = Omit<ISystemSettings, PinKey> & { [K in PinKey]: number | null };

// vollständige Antwort der Firmware (auch Felder, die diese Oberfläche nicht kennt, werden unverändert zurückgesendet)
const loadedRaw = ref<Record<string, unknown>>({});

const systemSettings = ref<SystemForm>({
  onewirePin: null,
  displaySclPin: null,
  displaySdaPin: null,
  displayAddress: null,
  stirPin: null,
  stirButtonPin: null,
  scheduleButtonPin: null,
  nextScheduleButtonPin: null,
  buzzerPin: null,
  buzzerTime: null,
  invertOutputs: false,
  mqttUri: "",
  temperatureScale: 0,
  appHeatAllowed: false,
  heatRequiresPump: false,
});

// liefert die Firmware mit GetSystemSettings: ist eine Recovery-Partition (Loader) vorhanden?
// null = unbekannt (ältere Firmware), dann Button nicht sperren
const recoveryAvailable = ref<boolean | null>(null);
// nur lesen; null = ältere Firmware ohne diese Angabe
const apiPinSet = ref<boolean | null>(null);
const outputPolarityConfirmed = ref<boolean | null>(null);

/*
 * Ausgangspolarität: die Firmware übernimmt invertOutputs NUR zusammen mit
 * "confirmOutputPolarity": true. Beides wird ausschließlich gesendet, wenn der Nutzer die Polarität
 * hier ausdrücklich bestätigt (Haken). Pflicht ist der Haken, wenn die Polarität noch unbestätigt
 * ist oder "Ausgänge invertieren" geändert wurde; ohne Haken wird invertOutputs nicht gesendet.
 */
const loadedInvertOutputs = ref<boolean>(false);
const polarityChecked = ref<boolean>(false);
const invertChanged = computed(() => systemSettings.value.invertOutputs !== loadedInvertOutputs.value);
const polarityNeedsConfirm = computed(() => outputPolarityConfirmed.value === false || invertChanged.value);
// geladene Temperaturskala (Wechsel rechnet Pläne um und löscht Verlauf/Sollwert)
const loadedScale = ref<number>(0);

// is same as enum TemperatureScale, but this wel never change, converting enum to options would be wastefull
const temperatureScales = computed(() => [
  { title: t("systemSettings.celsius"), value: 0 },
  { title: t("systemSettings.fahrenheit"), value: 1 },
]);

const alert = ref<string>("");
const alertType = ref<"error" | "success" | "warning" | "info">("info");

const form = ref<any>(null);
const busy = ref<boolean>(false);
const loading = ref<boolean>(false);
const loaded = ref<boolean>(false);
const loadError = ref<string>("");
// Fehler beim Speichern/bei Aktionen: bleibt sichtbar, bis der Nutzer ihn schließt (z. B. Liste der Pin-Konflikte)
const actionError = ref<string>("");
const actionErrorTitle = ref<string>("");

// API-PIN: leer = unverändert
const newPin = ref<string>("");
const newPinConfirm = ref<string>("");
const hidePin = ref<boolean>(true);

const snackbar = ref<boolean>(false);
const snackbarText = ref<string>("");

const notifySuccess = (text: string) => {
  snackbarText.value = text;
  snackbar.value = true;
};

const showError = (title: string, text: string) => {
  actionErrorTitle.value = title;
  actionError.value = text;
};

// Bestätigungsdialog für Neustart, Recovery, Werkseinstellungen, App-Heizen und PIN entfernen
type ConfirmAction = "reboot" | "recovery" | "factoryReset" | "appHeat" | "removePin";
const confirmAction = ref<ConfirmAction | null>(null);
const confirmDialog = computed({
  get: () => confirmAction.value != null,
  set: (v: boolean) => {
    if (!v) {
      confirmAction.value = null;
    }
  },
});

const confirmTexts = computed(() => {
  switch (confirmAction.value) {
    case "reboot":
      return { title: t("systemSettings.reboot_confirm_title"), text: [t("systemSettings.reboot_confirm_text")], yes: t("systemSettings.reboot"), color: "warning" };
    case "recovery":
      return { title: t("systemSettings.recovery_confirm_title"), text: [t("systemSettings.recovery_confirm_text")], yes: t("systemSettings.recovery"), color: "warning" };
    case "factoryReset":
      return {
        title: t("systemSettings.factory_reset_title"),
        text: [t("systemSettings.factory_reset_text"), t("systemSettings.factory_reset_text2")],
        yes: t("systemSettings.factory_reset_yes"),
        color: "red",
      };
    case "appHeat":
      return {
        title: t("systemSettings.app_heat_confirm_title"),
        text: [t("systemSettings.app_heat_warning"), t("systemSettings.app_heat_confirm_text")],
        yes: t("systemSettings.app_heat_confirm_yes"),
        color: "error",
      };
    case "removePin":
      return {
        title: t("systemSettings.pin_remove_confirm_title"),
        text: [t("systemSettings.pin_remove_confirm_text")],
        yes: t("systemSettings.pin_remove"),
        color: "warning",
      };
    default:
      return { title: "", text: [] as Array<string>, yes: "", color: "" };
  }
});

const pinChanged = computed(() => newPin.value !== "" || newPinConfirm.value !== "");

const pinRules = [(v: string) => v == null || v === "" || PIN_PATTERN.test(v) || t("systemSettings.pin_format")];
const pinConfirmRules = [(v: string) => (newPin.value === "" && (v == null || v === "")) || v === newPin.value || t("systemSettings.pin_mismatch")];

const num = (v: unknown): number | null => (typeof v === "number" && Number.isFinite(v) ? v : null);

const getData = async () => {
  loading.value = true;
  loadError.value = "";
  try {
    const apiResult = await webConn?.doPostRequest({ command: "GetSystemSettings", data: null });

    if (apiResult === undefined || apiResult.success === false || apiResult.data == null) {
      loadError.value = apiErrorText(t, te, apiResult, "general.load_failed");
      return;
    }

    const d = apiResult.data as Record<string, any>;
    loadedRaw.value = { ...d };
    recoveryAvailable.value = typeof d.recoveryAvailable === "boolean" ? d.recoveryAvailable : null;
    apiPinSet.value = typeof d.apiPinSet === "boolean" ? d.apiPinSet : null;
    outputPolarityConfirmed.value = typeof d.outputPolarityConfirmed === "boolean" ? d.outputPolarityConfirmed : null;

    const next: SystemForm = {
      ...systemSettings.value,
      invertOutputs: d.invertOutputs === true,
      mqttUri: typeof d.mqttUri === "string" ? d.mqttUri : "",
      temperatureScale: d.temperatureScale === 1 ? 1 : 0,
      // Standard laut Vertrag: aus
      appHeatAllowed: d.appHeatAllowed === true,
      heatRequiresPump: d.heatRequiresPump === true,
    };
    NUMBER_KEYS.forEach((k) => {
      next[k] = num(d[k]);
    });
    systemSettings.value = next;
    loadedInvertOutputs.value = next.invertOutputs;
    loadedScale.value = next.temperatureScale;
    polarityChecked.value = false;
    newPin.value = "";
    newPinConfirm.value = "";
    loaded.value = true;
  } finally {
    loading.value = false;
  }
};

onMounted(() => {
  getData();
});

/*
 * Speichern. pinOverride: "" = PIN entfernen; sonst gilt das PIN-Feld (leer = unverändert).
 */
const save = async (pinOverride?: string) => {
  if (busy.value || !loaded.value) {
    return;
  }
  actionError.value = "";

  const validation = await form.value?.validate();
  const s = systemSettings.value;
  const incomplete = NUMBER_KEYS.some((k) => s[k] == null);
  if ((validation != null && validation.valid === false) || incomplete) {
    showError(t("general.save_failed"), t("general.invalid_input"));
    return;
  }

  let apiPin = PIN_UNCHANGED;
  if (pinOverride !== undefined) {
    apiPin = pinOverride;
  } else if (pinChanged.value) {
    if (!PIN_PATTERN.test(newPin.value) || newPin.value !== newPinConfirm.value) {
      showError(t("general.save_failed"), t("general.invalid_input"));
      return;
    }
    apiPin = newPin.value;
  }

  // Polarität geändert, aber nicht ausdrücklich bestätigt: nicht speichern (sonst ginge die
  // Änderung stillschweigend verloren, weil invertOutputs ohne Bestätigung nicht gesendet wird)
  if (invertChanged.value && !polarityChecked.value) {
    showError(t("general.save_failed"), t("systemSettings.polarity_confirm_required"));
    return;
  }

  // nur-lesen-Felder nicht zurücksenden, unbekannte Felder unverändert lassen;
  // invertOutputs/confirmOutputPolarity nur bei ausdrücklicher Bestätigung (siehe oben)
  const { recoveryAvailable: _r, apiPinSet: _p, outputPolarityConfirmed: _o, invertOutputs: _rawInvert, confirmOutputPolarity: _rawConfirm, ...rest } = loadedRaw.value;
  const { invertOutputs: formInvert, ...formRest } = s;
  const data: Record<string, unknown> = {
    ...rest,
    ...formRest,
    apiPin,
  };
  if (polarityChecked.value) {
    data.invertOutputs = formInvert;
    data.confirmOutputPolarity = true;
  }
  const scaleChangedNow = s.temperatureScale !== loadedScale.value;
  // acceptDefaultApPassword nur so mitsenden, wie geladen
  if (typeof loadedRaw.value.acceptDefaultApPassword === "boolean") {
    data.acceptDefaultApPassword = loadedRaw.value.acceptDefaultApPassword;
  } else {
    delete data.acceptDefaultApPassword;
  }

  busy.value = true;
  try {
    const result = await webConn?.doPostRequest({ command: "SaveSystemSettings", data });
    if (result === undefined || !result.success) {
      showError(t("general.save_failed"), apiErrorText(t, te, result, "general.save_failed"));
      return;
    }

    // neue PIN im Browser merken (nur für diese Sitzung), damit die nächsten Befehle sie mitsenden
    if (apiPin === "") {
      clearStoredPin();
    } else if (apiPin !== PIN_UNCHANGED) {
      storePin(apiPin, false);
    }

    notifySuccess(t("settingsPage.saved_restart"));
    // Skala gewechselt: die Engine hat Pläne umgerechnet und den Verlauf gelöscht -> neu laden
    if (scaleChangedNow) {
      live.resetLog();
      appStore.getSystemSettings();
      appStore.getMashSchedules();
      alert.value = "";
    }
    // apiPinSet und outputPolarityConfirmed neu lesen
    await getData();
  } finally {
    busy.value = false;
  }
};

// gemeinsamer Ablauf für Neustart/Recovery/Werkseinstellungen
const runDeviceCommand = async (command: string) => {
  if (busy.value) {
    return;
  }
  actionError.value = "";

  busy.value = true;
  try {
    const result = await webConn?.doPostRequest({ command });
    if (result === undefined || !result.success) {
      showError(t("systemSettings.action_failed"), apiErrorText(t, te, result, "systemSettings.action_failed"));
      return;
    }

    notifySuccess(t("systemSettings.restarting"));
    setTimeout(() => {
      document.location.href = "/";
    }, 10000);
  } finally {
    busy.value = false;
  }
};

const confirmOk = async () => {
  const action = confirmAction.value;
  confirmAction.value = null;

  switch (action) {
    case "reboot":
      await runDeviceCommand("Reboot");
      break;
    case "recovery":
      await runDeviceCommand("BootIntoRecovery");
      break;
    case "factoryReset":
      await runDeviceCommand("FactoryReset");
      break;
    case "appHeat":
      // erst nach ausdrücklicher Bestätigung einschalten; wirksam erst nach dem Speichern
      systemSettings.value.appHeatAllowed = true;
      break;
    case "removePin":
      newPin.value = "";
      newPinConfirm.value = "";
      await save("");
      break;
    default:
      break;
  }
};

// Einschalten nur mit Rückfrage, Ausschalten sofort
const onAppHeatToggle = (value: boolean | null) => {
  if (value === true) {
    confirmAction.value = "appHeat";
  } else {
    systemSettings.value.appHeatAllowed = false;
  }
};

watch(
  () => systemSettings.value.temperatureScale,
  () => scaleChanged(),
);
function scaleChanged() {
  if (systemSettings.value.temperatureScale === loadedScale.value) {
    alert.value = "";
    return;
  }
  alertType.value = "warning";
  alert.value = t("systemSettings.scale_change_converts");
}
</script>

<template>
  <v-container class="pa-0" fluid>
    <!-- Betriebssicherheit: die Firmware lehnt diese Aktionen während eines Laufs ab -->
    <v-alert v-if="live.running" type="warning" class="mb-4">{{ t("general.locked_while_running") }}</v-alert>

    <v-alert v-if="loadError" type="error" class="mb-4" :title="t('general.load_failed')">
      <div>{{ loadError }}</div>
      <v-btn class="mt-3 touch-target" variant="outlined" :loading="loading" @click="getData">{{ t("settingsPage.reload") }}</v-btn>
    </v-alert>

    <!-- Ausgänge gesperrt, bis die Polarität einmal bestätigt (gespeichert) wurde -->
    <v-alert v-if="loaded && outputPolarityConfirmed === false" type="error" class="mb-4" :title="t('systemSettings.polarity_title')">
      <p>{{ t("systemSettings.polarity_text") }}</p>
      <p class="mt-2">{{ t("systemSettings.polarity_howto") }}</p>
    </v-alert>

    <v-alert :type="alertType" v-if="alert" class="mb-4" closable @click:close="alert = ''">{{ alert }}</v-alert>

    <v-alert v-if="actionError" type="error" class="mb-4" closable :title="actionErrorTitle" @click:close="actionError = ''">
      <div class="pre-line">{{ actionError }}</div>
    </v-alert>

    <v-progress-linear v-if="loading && !loaded" indeterminate class="mb-4" />

    <v-form v-if="loaded" ref="form" @submit.prevent>

      <div class="section-title">{{ t("systemSettings.section_safety") }}</div>

      <v-row class="mt-2">
        <v-col cols="12" md="8">
          <v-switch :model-value="systemSettings.appHeatAllowed" color="error" :label='t("systemSettings.app_heat_allowed")' hide-details
            @update:model-value="onAppHeatToggle" />
          <v-alert :type="systemSettings.appHeatAllowed ? 'warning' : 'info'" variant="tonal" density="compact" class="mt-2">
            {{ t("systemSettings.app_heat_warning") }}
          </v-alert>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="8">
          <v-switch v-model="systemSettings.heatRequiresPump" color="primary" :label='t("systemSettings.heat_requires_pump")'
            :hint='t("systemSettings.heat_requires_pump_hint")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="8">
          <v-checkbox v-model="systemSettings.invertOutputs" :label='t("systemSettings.invert")' :hint='t("systemSettings.invert_tooltip")' persistent-hint />
          <v-alert v-if="outputPolarityConfirmed === false" type="warning" variant="tonal" density="compact" class="mt-2">
            {{ t("systemSettings.polarity_field_hint") }}
          </v-alert>
          <!-- ausdrückliche Bestätigung: nur damit werden invertOutputs und confirmOutputPolarity gesendet -->
          <v-alert v-if="polarityNeedsConfirm" type="error" variant="tonal" class="mt-2" :title="t('systemSettings.polarity_confirm_title')">
            <p>{{ t("systemSettings.polarity_confirm_warning") }}</p>
            <p v-if="invertChanged" class="mt-2 font-weight-bold">{{ t("systemSettings.polarity_changed_warning") }}</p>
            <v-checkbox v-model="polarityChecked" color="error" class="mt-2" :label='t("systemSettings.polarity_confirm_check")' hide-details />
          </v-alert>
        </v-col>
      </v-row>

      <div class="section-title mt-6">{{ t("systemSettings.section_pin") }}</div>

      <v-row class="mt-2">
        <v-col cols="12" md="8">
          <v-chip v-if="apiPinSet !== null" :color="apiPinSet ? 'success' : 'default'" variant="tonal" class="mb-3">
            {{ apiPinSet ? t("systemSettings.pin_is_set") : t("systemSettings.pin_not_set") }}
          </v-chip>
          <p class="text-body-2">{{ t("systemSettings.pin_explanation") }}</p>
          <p class="text-body-2 mt-2">{{ t("systemSettings.pin_stop_hint") }}</p>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <v-text-field v-model="newPin" :type="hidePin ? 'password' : 'text'" inputmode="numeric" maxlength="8" autocomplete="new-password"
            :placeholder="apiPinSet ? PIN_UNCHANGED : ''" persistent-placeholder :label='apiPinSet ? t("systemSettings.pin_new_change") : t("systemSettings.pin_new")'
            :rules="pinRules" :hint='t("systemSettings.pin_hint")' persistent-hint
            :append-inner-icon="hidePin ? mdiEye : mdiEyeOutline" @click:append-inner="hidePin = !hidePin" />
        </v-col>
        <v-col cols="12" md="4">
          <v-text-field v-model="newPinConfirm" :type="hidePin ? 'password' : 'text'" inputmode="numeric" maxlength="8" autocomplete="new-password"
            :disabled="newPin === ''" :label='t("systemSettings.pin_confirm")' :rules="pinConfirmRules" />
        </v-col>
      </v-row>

      <v-row v-if="apiPinSet">
        <v-col cols="12" md="4">
          <v-btn color="warning" variant="outlined" class="touch-target" :disabled="busy || live.running" @click="confirmAction = 'removePin'">
            {{ t("systemSettings.pin_remove") }}
          </v-btn>
        </v-col>
      </v-row>

      <div class="section-title mt-6">{{ t("systemSettings.section_hardware") }}</div>

      <v-row class="mt-2">
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.onewirePin" :min="0" :max="48" integer :label='t("systemSettings.onewire_pin")'
            :hint='t("systemSettings.onewire_pin_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.displaySclPin" :min="0" :max="48" integer :label='t("systemSettings.display_scl_pin")'
            :hint='t("systemSettings.display_scl_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.displaySdaPin" :min="0" :max="48" integer :label='t("systemSettings.display_sda_pin")'
            :hint='t("systemSettings.display_sda_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.displayAddress" :min="8" :max="119" integer :label='t("systemSettings.display_address")'
            :hint='t("systemSettings.display_address_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.stirPin" :min="0" :max="48" integer :label='t("systemSettings.stir_pin")'
            :hint='t("systemSettings.stir_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <!-- Taster: Firmware akzeptiert nur 0–33 -->
          <NumberField v-model="systemSettings.stirButtonPin" :min="0" :max="33" integer :label='t("systemSettings.stir_button_pin")'
            :hint='t("systemSettings.button_pin_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.scheduleButtonPin" :min="0" :max="33" integer :label='t("systemSettings.schedule_button_pin")'
            :hint='t("systemSettings.button_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.nextScheduleButtonPin" :min="0" :max="33" integer :label='t("systemSettings.next_schedule_button_pin")'
            :hint='t("systemSettings.button_pin_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.buzzerPin" :min="0" :max="48" integer :label='t("systemSettings.buzzer_pin")'
            :hint='t("systemSettings.buzzer_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <NumberField v-model="systemSettings.buzzerTime" :min="0" :max="60" integer :label='t("systemSettings.buzzer_time")'
            :hint='t("systemSettings.buzzer_time_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row v-if="systemSettings.buzzerPin === 0">
        <v-col cols="12" md="8">
          <v-alert type="info" variant="tonal" density="compact">{{ t("systemSettings.no_buzzer_hint") }}</v-alert>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="6">
          <v-text-field v-model="systemSettings.mqttUri" placeholder="mqtt://user:password@192.168.0.1:1883" :label='t("systemSettings.mqtt_uri")'
            :hint='t("systemSettings.mqtt_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <v-select :label='t("systemSettings.temperature_scale")' v-model="systemSettings.temperatureScale"
            :items="temperatureScales" />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn color="primary" variant="flat" class="mt-4 mr-2 touch-target" :loading="busy" :disabled="busy || live.running" @click="save()">{{ t("general.save") }} </v-btn>
        </v-col>
      </v-row>
    </v-form>

    <v-row class="mt-6">
      <v-col cols="12" md="3">
        <v-btn name="reboot" color="warning" variant="outlined" class="mt-4 mr-2 touch-target" :disabled="busy || live.running" @click="confirmAction = 'reboot'">
          {{ t("systemSettings.reboot") }} </v-btn>
      </v-col>
      <v-col cols="12" md="3">
        <v-btn name="factoryreset" color="error" variant="outlined" class="mt-4 mr-2 touch-target" :disabled="busy || live.running" @click="confirmAction = 'factoryReset'">
          {{ t("systemSettings.factory_reset") }} </v-btn>
      </v-col>
    </v-row>

    <v-row>
      <v-col cols="12" md="12">
        <p>{{ t("systemSettings.recovery_text") }}</p>
        <p v-if="recoveryAvailable === false" class="text-error mt-2">{{ t("systemSettings.recovery_not_available") }}</p>
        <v-btn name="recovery" color="warning" variant="outlined" class="mt-4 mr-2 touch-target" :disabled="busy || live.running || recoveryAvailable === false" @click="confirmAction = 'recovery'">
          {{ t("systemSettings.recovery") }} </v-btn>
      </v-col>
    </v-row>

    <v-dialog v-model="confirmDialog" max-width="560px">
      <v-card>
        <v-card-title class="text-h5 text-wrap">{{ confirmTexts.title }}</v-card-title>
        <v-card-text>
          <p v-for="(paragraph, i) in confirmTexts.text" :key="i" :class="i > 0 ? 'mt-3' : ''">{{ paragraph }}</p>
        </v-card-text>
        <v-card-actions class="flex-wrap">
          <v-spacer />
          <v-btn variant="outlined" class="touch-target" @click="confirmAction = null">{{ t("general.cancel") }}</v-btn>
          <v-btn variant="outlined" class="touch-target" :color="confirmTexts.color" @click="confirmOk">{{ confirmTexts.yes }}</v-btn>
          <v-spacer />
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-snackbar v-model="snackbar" color="success" :timeout="5000">
      {{ snackbarText }}
      <template v-slot:actions>
        <v-btn variant="text" class="touch-target" @click="snackbar = false">{{ t("general.close") }}</v-btn>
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
