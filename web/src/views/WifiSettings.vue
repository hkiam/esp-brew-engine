<script lang="ts" setup>
import NumberField from "@/components/NumberField.vue";
import { apiErrorText } from "@/helpers/apiErrors";
import WebConn from "@/helpers/webConn";
import { IWifiNetwork } from "@/interfaces/IWifiNetwork";
import { IWifiSettings } from "@/interfaces/IWifiSettings";
import { mdiConnection, mdiEye, mdiEyeOutline } from "@mdi/js";
import { computed, inject, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t, te } = useI18n({ useScope: "global" });

const webConn = inject<WebConn>("webConn");

// Die Firmware liefert das gespeicherte Passwort nie aus, sondern nur diesen Platzhalter.
// Kommt er unverändert zurück, behält sie das bisherige Passwort.
const PASSWORD_PLACEHOLDER = "********";

// Grenzen der Sendeleistung (dBm) wie bisher am Schieberegler
const POWER_MIN = 10;
const POWER_MAX = 20;

// maxPower: gültige Zahl oder null (leer/ungültig)
type WifiForm = Omit<IWifiSettings, "maxPower"> & { maxPower: number | null };

const wifiSettings = ref<WifiForm>({
  ssid: "",
  password: "",
  enableAP: true,
  maxPower: null,
});

const dialogData = ref<IWifiSettings>({
  // add default value, vue has issues with null values atm
  ssid: "",
  password: "",
  enableAP: false,
  maxPower: 0,
});

const wifiNetworks = ref<Array<IWifiNetwork>>([]);

const networkTableHeaders = ref<Array<any>>([
  { title: t("wifiSettings.ssid"), key: "ssid", align: "start" },
  { title: t("wifiSettings.rssi"), key: "rssi", align: "start" },
  { title: t("wifiSettings.channel"), key: "channel", align: "start" },
  { title: t("wifiSettings.type"), key: "authMode", align: "start" },
  { title: t("wifiSettings.actions"), key: "actions", sortable: false },
]);
const connectDialog = ref<boolean>(false);

const alert = ref<string>("");
const alertType = ref<"error" | "success" | "warning" | "info">("info");

const hidePwd = ref<boolean>(true);
const hideDialogPwd = ref<boolean>(true);

const form = ref<any>(null);
const dialogForm = ref<any>(null);
const saving = ref<boolean>(false);
const scanning = ref<boolean>(false);
const loading = ref<boolean>(false);
const loaded = ref<boolean>(false);
const loadError = ref<string>("");
// Fehler bleiben sichtbar, bis der Nutzer sie schließt
const actionError = ref<string>("");
const actionErrorTitle = ref<string>("");

// Erfolgsmeldung
const snackbar = ref<boolean>(false);
const snackbarText = ref<string>("");

const showError = (title: string, text: string) => {
  actionErrorTitle.value = title;
  actionError.value = text;
};

const passwordIsPlaceholder = computed(() => wifiSettings.value.password === PASSWORD_PLACEHOLDER);

const ssidRules = [(v: string) => (v != null && v.length >= 1 && v.length <= 32) || t("wifiSettings.msg_ssid_length")];

// leer (offenes Netz) oder 8–63 Zeichen; der Platzhalter ist immer erlaubt
const passwordRules = [(v: string) => v == null || v === "" || v === PASSWORD_PLACEHOLDER || (v.length >= 8 && v.length <= 63) || t("wifiSettings.msg_password_length")];
const dialogPasswordRules = [(v: string) => v == null || v === "" || (v.length >= 8 && v.length <= 63) || t("wifiSettings.msg_password_length")];

const getData = async () => {
  loading.value = true;
  loadError.value = "";
  try {
    const apiResult = await webConn?.doPostRequest({ command: "GetWifiSettings", data: null });

    if (apiResult === undefined || apiResult.success === false || apiResult.data == null) {
      loadError.value = apiErrorText(t, te, apiResult, "general.load_failed");
      return;
    }
    const d = apiResult.data;
    const power = typeof d.maxPower === "number" && Number.isFinite(d.maxPower) ? d.maxPower : null;
    wifiSettings.value = {
      ...d,
      ssid: typeof d.ssid === "string" ? d.ssid : "",
      password: typeof d.password === "string" ? d.password : "",
      enableAP: d.enableAP === true,
      // außerhalb der Grenzen: Feld leer lassen, der Nutzer muss einen gültigen Wert eintragen
      maxPower: power != null && power >= POWER_MIN && power <= POWER_MAX ? Math.round(power) : null,
    };
    hidePwd.value = true;
    loaded.value = true;
  } finally {
    loading.value = false;
  }
};

const scanForNetworks = async () => {
  if (scanning.value) {
    return;
  }

  const requestData = {
    command: "ScanWifi",
    data: null,
  };

  alert.value = t("wifiSettings.msg_wait");
  alertType.value = "info";
  actionError.value = "";
  scanning.value = true;

  try {
    // ein Scan dauert auf dem ESP32 mehrere Sekunden
    const apiResult = await webConn?.doPostRequest(requestData, 20000);

    alert.value = ""; // clear alert

    if (apiResult === undefined || apiResult.success === false) {
      showError(t("wifiSettings.scan_failed"), apiErrorText(t, te, apiResult, "wifiSettings.scan_failed"));
      return;
    }
    wifiNetworks.value = apiResult.data;
  } finally {
    scanning.value = false;
  }
};

const showConnectDialog = async (item: IWifiNetwork) => {
  dialogData.value.ssid = item.ssid;
  // neues Netz: das gespeicherte Passwort gehört zu einem anderen Netz, daher leer beginnen
  dialogData.value.password = "";
  dialogData.value.enableAP = false;
  hideDialogPwd.value = true;
  connectDialog.value = true;
};

const save = async () => {
  if (saving.value || !loaded.value) {
    return;
  }
  actionError.value = "";

  const validation = await form.value?.validate();
  const power = wifiSettings.value.maxPower;
  if ((validation != null && validation.valid === false) || power == null) {
    showError(t("general.save_failed"), t("general.invalid_input"));
    return;
  }

  alert.value = "";

  const data: IWifiSettings = { ...wifiSettings.value, maxPower: power };

  saving.value = true;
  try {
    const result = await webConn?.doPostRequest({ command: "SaveWifiSettings", data });
    if (result === undefined || !result.success) {
      showError(t("general.save_failed"), apiErrorText(t, te, result, "general.save_failed"));
      return;
    }
    snackbarText.value = t("settingsPage.saved_restart");
    snackbar.value = true;
  } finally {
    saving.value = false;
  }
};

const closeConnectDialog = async () => {
  const validation = await dialogForm.value?.validate();
  if (validation != null && validation.valid === false) {
    return;
  }

  wifiSettings.value.ssid = dialogData.value.ssid;
  wifiSettings.value.password = dialogData.value.password;
  wifiSettings.value.enableAP = false;
  connectDialog.value = false;
  save();
};

const togglePwd = () => {
  // den Platzhalter nicht im Klartext zeigen, er ist nicht das echte Passwort
  if (passwordIsPlaceholder.value) {
    return;
  }
  hidePwd.value = !hidePwd.value;
};

onMounted(() => {
  getData();
});
</script>

<template>
  <v-container class="pa-0" fluid>
    <v-alert v-if="loadError" type="error" class="mb-4" :title="t('general.load_failed')">
      <div>{{ loadError }}</div>
      <v-btn class="mt-3 touch-target" variant="outlined" :loading="loading" @click="getData">{{ t("settingsPage.reload") }}</v-btn>
    </v-alert>
    <v-alert :type="alertType" v-if="alert" class="mb-4" closable @click:close="alert = ''">{{ alert }}</v-alert>
    <v-alert v-if="actionError" type="error" class="mb-4" closable :title="actionErrorTitle" @click:close="actionError = ''">
      <div class="pre-line">{{ actionError }}</div>
    </v-alert>
    <v-progress-linear v-if="loading && !loaded" indeterminate class="mb-4" />
    <v-form v-if="loaded" ref="form" @submit.prevent>

      <v-row>
        <v-col cols="12" md="6">
          <!-- Umschalten leert die Felder nicht mehr: SSID/Passwort bleiben erhalten -->
          <v-switch v-model="wifiSettings.enableAP" :label='t("wifiSettings.access_point_mode")' color="red" :hint='t("wifiSettings.access_point_modeDesc")' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="6">
          <v-text-field v-model="wifiSettings.ssid" :label='wifiSettings.enableAP ? t("wifiSettings.access_point_name") : t("wifiSettings.join_network")' maxlength="32" counter="32" :rules="ssidRules" />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" md="6">
          <v-text-field v-model="wifiSettings.password" :type="hidePwd || passwordIsPlaceholder ? 'password' : 'text'" :label='t("wifiSettings.password")'
            :append-inner-icon="passwordIsPlaceholder ? undefined : hidePwd ? mdiEye : mdiEyeOutline" @click:append-inner="togglePwd" maxlength="63" autocomplete="new-password"
            :rules="passwordRules" :hint='passwordIsPlaceholder ? t("wifiSettings.password_keep_hint") : t("wifiSettings.password_hint")' persistent-hint />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" md="6">
          <NumberField v-model="wifiSettings.maxPower" :min="POWER_MIN" :max="POWER_MAX" integer suffix="dBm" :label='t("wifiSettings.max_wifi_power")'
            :hint='t("wifiSettings.max_wifi_power_hint", { min: POWER_MIN, max: POWER_MAX })' persistent-hint />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn color="primary" variant="flat" class="mt-4 mr-2 touch-target" :loading="saving" :disabled="saving" @click="save"> {{ t("general.save") }} </v-btn>
        </v-col>
      </v-row>
    </v-form>

    <v-row class="mt-6">
      <v-col cols="12" md="12">
        <v-data-table :headers="networkTableHeaders" :items="wifiNetworks" density="compact" item-value="ssid">
          <template v-slot:top>
            <v-toolbar density="compact">
              <v-toolbar-title>{{ t("wifiSettings.found_networks") }}</v-toolbar-title>
              <v-spacer />
              <v-btn color="primary" variant="tonal" class="mr-2 touch-target" :loading="scanning" :disabled="scanning" @click="scanForNetworks()">
                {{ t("wifiSettings.scan") }}
              </v-btn>
            </v-toolbar>
          </template>
          <template v-slot:[`item.actions`]="{ item }">
            <v-btn variant="text" :icon="mdiConnection" :aria-label='t("wifiSettings.connect_aria", { ssid: item.ssid })' :title='t("wifiSettings.connect")' @click="showConnectDialog(item)" />
          </template>
        </v-data-table>
      </v-col>
    </v-row>

    <v-dialog v-model="connectDialog" max-width="500px">
      <v-card>
        <v-toolbar density="compact" color="dialog-header">
          <v-toolbar-title>{{ t("wifiSettings.connect") }}</v-toolbar-title>
        </v-toolbar>

        <v-card-text>
          <v-form ref="dialogForm" @submit.prevent>
            <v-container>
              <v-row>
                <v-text-field v-model="dialogData.ssid" :label='t("wifiSettings.ssid")' readonly />
              </v-row>
              <v-row>
                <v-text-field v-model="dialogData.password" :type="hideDialogPwd ? 'password' : 'text'" :label='t("wifiSettings.password")'
                  :append-inner-icon="hideDialogPwd ? mdiEye : mdiEyeOutline" @click:append-inner="hideDialogPwd = !hideDialogPwd" maxlength="63"
                  autocomplete="new-password" :rules="dialogPasswordRules" :hint='t("wifiSettings.password_hint")' persistent-hint />
              </v-row>
            </v-container>
          </v-form>
        </v-card-text>

        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" class="touch-target" @click="connectDialog = false">
            {{ t("general.cancel") }}
          </v-btn>
          <v-btn color="primary" variant="flat" class="touch-target" :loading="saving" :disabled="saving || !loaded" @click="closeConnectDialog">
            {{ t("wifiSettings.connect") }}
          </v-btn>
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
