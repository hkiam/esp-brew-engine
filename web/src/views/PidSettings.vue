<script lang="ts" setup>
import WebConn from "@/helpers/webConn";
import { IPidSettings } from "@/interfaces/IPidSettings";
import { inject, onBeforeUnmount, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const webConn = inject<WebConn>("webConn");

const pidSettings = ref<IPidSettings>({
  // add default value, vue heeft issues met default null waardes
  kP: 0,
  kI: 0,
  kD: 0,
  boilkP: 0,
  boilkI: 0,
  boilkD: 0,
  pidLoopTime: 60,
  stepInterval: 60,
  boostModeUntil: 85,
  boilTemperature: 100,
  boilPower: 100,
});

const form = ref<any>(null);
const saving = ref<boolean>(false);

// Rückmeldung nach dem Speichern (grün = ok, rot = Fehler)
const snackbar = ref<boolean>(false);
const snackbarText = ref<string>("");
const snackbarColor = ref<string>("success");

const notify = (success: boolean, message?: string | null) => {
  snackbarColor.value = success ? "success" : "error";
  if (success) {
    snackbarText.value = message ? message : t("general.saved");
  } else {
    snackbarText.value = message ? `${t("general.save_failed")}: ${message}` : t("general.save_failed");
  }
  snackbar.value = true;
};

// Validierungsregel für Zahlfelder (Bereich wie in der Firmware geprüft)
const range = (min: number, max: number) => (v: any) => {
  if (v === "" || v === null || v === undefined) {
    return t("general.required");
  }
  const n = Number(v);
  return (Number.isFinite(n) && n >= min && n <= max) || t("general.value_range", { min, max });
};

const getData = async () => {
  const requestData = {
    command: "GetPIDSettings",
    data: null,
  };

  const apiResult = await webConn?.doPostRequest(requestData);

  if (apiResult === undefined || apiResult.success === false) {
    if (apiResult?.message) {
      snackbarColor.value = "error";
      snackbarText.value = apiResult.message;
      snackbar.value = true;
    }
    return;
  }

  // ältere Firmware liefert die Kochfelder evtl. nicht -> Standardwerte behalten
  pidSettings.value = {
    ...pidSettings.value,
    ...apiResult.data,
  };
};

onMounted(() => {
  getData();
});

onBeforeUnmount(() => {});

const save = async () => {
  if (pidSettings.value == null || saving.value) {
    return;
  }

  const validation = await form.value?.validate();
  if (validation != null && validation.valid === false) {
    notify(false, t("general.invalid_input"));
    return;
  }

  const s = pidSettings.value;
  // alles als Zahl senden (leere Felder liefern sonst Strings); kP/kI/kD dürfen Nachkommastellen haben
  const data: IPidSettings = {
    kP: Number(s.kP),
    kI: Number(s.kI),
    kD: Number(s.kD),
    boilkP: Number(s.boilkP),
    boilkI: Number(s.boilkI),
    boilkD: Number(s.boilkD),
    pidLoopTime: Math.round(Number(s.pidLoopTime)),
    stepInterval: Math.round(Number(s.stepInterval)),
    boostModeUntil: Math.round(Number(s.boostModeUntil)),
    boilTemperature: Number(s.boilTemperature),
    boilPower: Math.round(Number(s.boilPower)),
  };

  const requestData = {
    command: "SavePIDSettings",
    data,
  };

  saving.value = true;
  try {
    const result = await webConn?.doPostRequest(requestData);
    if (result === undefined) {
      notify(false);
      return;
    }
    notify(result.success, result.message);
    if (result.success) {
      pidSettings.value = data;
    }
  } finally {
    saving.value = false;
  }
};
</script>

<template>
  <v-container class="pa-0" fluid>
    <v-form ref="form" @submit.prevent>

      <v-row>
        <v-col cols="12" md="6">
          <v-text-field type="number" v-model.number="pidSettings.pidLoopTime" :label="t('pidSettings.pidLoopTime')" :min="5" :max="600" :step="1"
            :rules="[range(5, 600)]" :hint="t('pidSettings.pidLoopTime_tooltip')" persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="6">
          <v-text-field type="number" v-model.number="pidSettings.stepInterval" :label="t('pidSettings.stepInterval')" :min="10" :max="3600" :step="1"
            :rules="[range(10, 3600)]" :hint="t('pidSettings.stepInterval_tooltip')" persistent-hint />
        </v-col>
      </v-row>

      <div class="section-title">{{ t('pidSettings.mash') }}</div>

      <v-row class="mt-4 mb-2">
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.kP" label="P" :min="0" :max="1000" :step="0.1" :rules="[range(0, 1000)]" />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.kI" label="I" :min="0" :max="1000" :step="0.1" :rules="[range(0, 1000)]" />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.kD" label="D" :min="0" :max="1000" :step="0.1" :rules="[range(0, 1000)]" />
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
          <v-text-field type="number" v-model.number="pidSettings.boilTemperature" :label="t('pidSettings.boil_temperature')" :min="80" :max="105" :step="0.1"
            :rules="[range(80, 105)]" :hint="t('pidSettings.boil_temperature_hint')" persistent-hint />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.boilPower" :label="t('pidSettings.boil_power')" :min="10" :max="100" :step="1"
            :rules="[range(10, 100)]" :hint="t('pidSettings.boil_power_hint')" persistent-hint />
        </v-col>
      </v-row>

      <div class="text-body-2 mt-4">{{ t('pidSettings.boil_pid') }}</div>

      <v-row class="mt-2 mb-2">
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.boilkP" label="P" :min="0" :max="1000" :step="0.1" :rules="[range(0, 1000)]" />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.boilkI" label="I" :min="0" :max="1000" :step="0.1" :rules="[range(0, 1000)]" />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.boilkD" label="D" :min="0" :max="1000" :step="0.1" :rules="[range(0, 1000)]" />
        </v-col>
      </v-row>

      <div class="section-title">{{ t('pidSettings.boost') }}</div>

      <v-row class="mt-4 mb-2">
        <v-col cols="12" md="6">
          <v-text-field type="number" v-model.number="pidSettings.boostModeUntil" :label="t('pidSettings.boost_until')" :min="0" :max="100" :step="1"
            :rules="[range(0, 100)]" :hint="t('pidSettings.boost_until_tooltip')" persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn color="primary" variant="flat" class="mt-4 mr-2" :loading="saving" :disabled="saving" @click="save"> {{ t('general.save') }} </v-btn>
        </v-col>
      </v-row>

    </v-form>

    <v-snackbar v-model="snackbar" :color="snackbarColor" :timeout="snackbarColor === 'error' ? 8000 : 3000">
      {{ snackbarText }}
      <template v-slot:actions>
        <v-btn variant="text" @click="snackbar = false">{{ t('general.close') }}</v-btn>
      </template>
    </v-snackbar>
  </v-container>
</template>
