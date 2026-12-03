<script lang="ts" setup>
import WebConn from "@/helpers/webConn";
import { useLiveStore } from "@/store/live";
import { ISystemSettings } from "@/interfaces/ISystemSettings";
import { computed, inject, onBeforeUnmount, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });
const live = useLiveStore();

const webConn = inject<WebConn>("webConn");

const systemSettings = ref<ISystemSettings>({
  // add default value, vue has issues with null values atm
  onewirePin: 0,
  displaySclPin: 0,
  displaySdaPin: 0,
  displayAddress: 39,
  stirPin: 0,
  stirButtonPin: 13,
  scheduleButtonPin: 14,
  nextScheduleButtonPin: 26,
  buzzerPin: 0,
  buzzerTime: 2,
  invertOutputs: false,
  mqttUri: "",
  temperatureScale: 0,
});

// liefert die Firmware mit GetSystemSettings: ist eine Recovery-Partition (Loader) vorhanden?
// null = unbekannt (ältere Firmware), dann Button nicht sperren
const recoveryAvailable = ref<boolean | null>(null);

// is same as enum TemperatureScale, but this wel never change, converting enum to options would be wastefull
const temperatureScales = [
  { title: t("systemSettings.celsius"), value: 0 },
  { title: t("systemSettings.fahrenheit"), value: 1 },
];

const alert = ref<string>("");
const alertType = ref<"error" | "success" | "warning" | "info">("info");

const form = ref<any>(null);
const busy = ref<boolean>(false);

// Rückmeldung nach Aktionen (grün = ok, rot = Fehler)
const snackbar = ref<boolean>(false);
const snackbarText = ref<string>("");
const snackbarColor = ref<string>("success");

const notify = (success: boolean, message?: string | null, failPrefix: string = t("general.save_failed")) => {
  snackbarColor.value = success ? "success" : "error";
  if (success) {
    snackbarText.value = message ? message : t("general.saved");
  } else {
    snackbarText.value = message ? `${failPrefix}: ${message}` : failPrefix;
  }
  snackbar.value = true;
};

// Bestätigungsdialog für Neustart, Recovery und Werkseinstellungen
type ConfirmAction = "reboot" | "recovery" | "factoryReset";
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
    default:
      return { title: "", text: [] as Array<string>, yes: "", color: "" };
  }
});

const pinRange = (min: number, max: number) => (v: any) => {
  if (v === "" || v === null || v === undefined) {
    return t("general.required");
  }
  const n = Number(v);
  return (Number.isInteger(n) && n >= min && n <= max) || t("general.value_range", { min, max });
};

const getData = async () => {
  const requestData = {
    command: "GetSystemSettings",
    data: null,
  };

  const apiResult = await webConn?.doPostRequest(requestData);

  if (apiResult === undefined || apiResult.success === false) {
    if (apiResult?.message) {
      notify(false, apiResult.message, t("general.load_failed"));
    }
    return;
  }

  const { recoveryAvailable: recovery, ...settings } = apiResult.data;
  recoveryAvailable.value = typeof recovery === "boolean" ? recovery : null;
  systemSettings.value = settings;
};

onMounted(() => {
  getData();
});

onBeforeUnmount(() => {});

const save = async () => {
  if (systemSettings.value == null || busy.value) {
    return;
  }

  const validation = await form.value?.validate();
  if (validation != null && validation.valid === false) {
    notify(false, t("general.invalid_input"));
    return;
  }

  const s = systemSettings.value;
  // Firmware erwartet Ganzzahlen für Pins/Adresse (is_number_integer)
  const data: ISystemSettings = {
    ...s,
    onewirePin: Math.round(Number(s.onewirePin)),
    displaySclPin: Math.round(Number(s.displaySclPin)),
    displaySdaPin: Math.round(Number(s.displaySdaPin)),
    displayAddress: Math.round(Number(s.displayAddress)),
    stirPin: Math.round(Number(s.stirPin)),
    stirButtonPin: Math.round(Number(s.stirButtonPin)),
    scheduleButtonPin: Math.round(Number(s.scheduleButtonPin)),
    nextScheduleButtonPin: Math.round(Number(s.nextScheduleButtonPin)),
    buzzerPin: Math.round(Number(s.buzzerPin)),
    buzzerTime: Math.round(Number(s.buzzerTime)),
  };

  const requestData = {
    command: "SaveSystemSettings",
    data,
  };

  busy.value = true;
  try {
    const result = await webConn?.doPostRequest(requestData);
    if (result === undefined) {
      notify(false);
      return;
    }
    notify(result.success, result.message);
  } finally {
    busy.value = false;
  }
};

// gemeinsamer Ablauf für Neustart/Recovery/Werkseinstellungen
const runDeviceCommand = async (command: string) => {
  if (busy.value) {
    return;
  }

  busy.value = true;
  try {
    const result = await webConn?.doPostRequest({ command });
    if (result === undefined) {
      notify(false, null, t("systemSettings.action_failed"));
      return;
    }

    if (result.success) {
      notify(true, result.message ? result.message : t("systemSettings.restarting"));
      setTimeout(() => {
        document.location.href = "/";
      }, 10000);
    } else {
      notify(false, result.message, t("systemSettings.action_failed"));
    }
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
    default:
      break;
  }
};

const scaleChanged = () => {
  alertType.value = "info";
  alert.value = t("systemSettings.mash_cant_be_converted");
};
</script>

<template>
  <v-container class="pa-0" fluid>
    <!-- Betriebssicherheit: die Firmware lehnt diese Aktionen während eines Laufs ab -->
    <v-alert v-if="live.running" type="warning" class="mb-4">{{ t("general.locked_while_running") }}</v-alert>
    <v-alert :type="alertType" v-if="alert" closable @click:close="alert = ''">{{ alert }}</v-alert>
    <v-form ref="form" @submit.prevent>

      <v-row>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="0" max="48" step="1" v-model.number="systemSettings.onewirePin" :label='t("systemSettings.onewire_pin")'
            :rules="[pinRange(0, 48)]" :hint='t("systemSettings.onewire_pin_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="0" max="48" step="1" v-model.number="systemSettings.displaySclPin" :label='t("systemSettings.display_scl_pin")'
            :rules="[pinRange(0, 48)]" :hint='t("systemSettings.display_scl_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="0" max="48" step="1" v-model.number="systemSettings.displaySdaPin" :label='t("systemSettings.display_sda_pin")'
            :rules="[pinRange(0, 48)]" :hint='t("systemSettings.display_sda_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="8" max="119" step="1" v-model.number="systemSettings.displayAddress" :label='t("systemSettings.display_address")'
            :rules="[pinRange(8, 119)]" :hint='t("systemSettings.display_address_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="0" max="48" step="1" v-model.number="systemSettings.stirPin" :label='t("systemSettings.stir_pin")'
            :rules="[pinRange(0, 48)]" :hint='t("systemSettings.stir_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <!-- Taster: Firmware akzeptiert nur 0–33 -->
          <v-text-field type="number" min="0" max="33" step="1" v-model.number="systemSettings.stirButtonPin" :label='t("systemSettings.stir_button_pin")'
            :rules="[pinRange(0, 33)]" :hint='t("systemSettings.button_pin_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="0" max="33" step="1" v-model.number="systemSettings.scheduleButtonPin" :label='t("systemSettings.schedule_button_pin")'
            :rules="[pinRange(0, 33)]" :hint='t("systemSettings.button_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="0" max="33" step="1" v-model.number="systemSettings.nextScheduleButtonPin" :label='t("systemSettings.next_schedule_button_pin")'
            :rules="[pinRange(0, 33)]" :hint='t("systemSettings.button_pin_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="0" max="48" step="1" v-model.number="systemSettings.buzzerPin" :label='t("systemSettings.buzzer_pin")'
            :rules="[pinRange(0, 48)]" :hint='t("systemSettings.buzzer_pin_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="4">
          <v-text-field type="number" min="0" max="60" step="1" v-model.number="systemSettings.buzzerTime" :label='t("systemSettings.buzzer_time")'
            :rules="[pinRange(0, 60)]" :hint='t("systemSettings.buzzer_time_tooltip")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="6">
          <v-checkbox v-model="systemSettings.invertOutputs" :label='t("systemSettings.invert")' :hint='t("systemSettings.invert_tooltip")' persistent-hint />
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
            :items="temperatureScales" @update:model-value="scaleChanged" />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn color="primary" variant="flat" class="mt-4 mr-2" :loading="busy" :disabled="busy || live.running" @click="save">{{ t("general.save") }} </v-btn>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="12" />
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn name="reboot" color="warning" variant="outlined" class="mt-4 mr-2" :disabled="busy || live.running" @click="confirmAction = 'reboot'">
            {{ t("systemSettings.reboot") }} </v-btn>
        </v-col>
        <v-col cols="12" md="3">
          <v-btn name="factoryreset" color="error" variant="outlined" class="mt-4 mr-2" :disabled="busy || live.running" @click="confirmAction = 'factoryReset'">
            {{ t("systemSettings.factory_reset") }} </v-btn>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="12">
          <p>{{ t("systemSettings.recovery_text") }}</p>
          <p v-if="recoveryAvailable === false" class="text-error mt-2">{{ t("systemSettings.recovery_not_available") }}</p>
          <v-btn name="recovery" color="warning" variant="outlined" class="mt-4 mr-2" :disabled="busy || live.running || recoveryAvailable === false" @click="confirmAction = 'recovery'">
            {{ t("systemSettings.recovery") }} </v-btn>
        </v-col>
      </v-row>
    </v-form>

    <v-dialog v-model="confirmDialog" max-width="500px">
      <v-card>
        <v-card-title class="text-h5">{{ confirmTexts.title }}</v-card-title>
        <v-card-text>
          <p v-for="(paragraph, i) in confirmTexts.text" :key="i" :class="i > 0 ? 'mt-3' : ''">{{ paragraph }}</p>
        </v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="outlined" @click="confirmAction = null">{{ t("general.cancel") }}</v-btn>
          <v-btn variant="outlined" :color="confirmTexts.color" @click="confirmOk">{{ confirmTexts.yes }}</v-btn>
          <v-spacer />
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-snackbar v-model="snackbar" :color="snackbarColor" :timeout="snackbarColor === 'error' ? 8000 : 5000">
      {{ snackbarText }}
      <template v-slot:actions>
        <v-btn variant="text" @click="snackbar = false">{{ t("general.close") }}</v-btn>
      </template>
    </v-snackbar>
  </v-container>
</template>
