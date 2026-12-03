<script lang="ts" setup>
import WebConn from "@/helpers/webConn";
import { IWifiNetwork } from "@/interfaces/IWifiNetwork";
import { IWifiSettings } from "@/interfaces/IWifiSettings";
import { mdiConnection, mdiEye, mdiEyeOutline } from "@mdi/js";
import { computed, inject, onBeforeUnmount, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const webConn = inject<WebConn>("webConn");

// Die Firmware liefert das gespeicherte Passwort nie aus, sondern nur diesen Platzhalter.
// Kommt er unverändert zurück, behält sie das bisherige Passwort.
const PASSWORD_PLACEHOLDER = "********";

const wifiSettings = ref<IWifiSettings>({
  // add default value, vue has issues with null values atm
  ssid: "",
  password: "",
  enableAP: true,
  maxPower: 20,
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

const passwordIsPlaceholder = computed(() => wifiSettings.value.password === PASSWORD_PLACEHOLDER);

const ssidRules = [(v: string) => (v != null && v.length >= 1 && v.length <= 32) || t("wifiSettings.msg_ssid_length")];

// leer (offenes Netz) oder 8–63 Zeichen; der Platzhalter ist immer erlaubt
const passwordRules = [(v: string) => v == null || v === "" || v === PASSWORD_PLACEHOLDER || (v.length >= 8 && v.length <= 63) || t("wifiSettings.msg_password_length")];
const dialogPasswordRules = [(v: string) => v == null || v === "" || (v.length >= 8 && v.length <= 63) || t("wifiSettings.msg_password_length")];

const getData = async () => {
  const requestData = {
    command: "GetWifiSettings",
    data: null,
  };

  const apiResult = await webConn?.doPostRequest(requestData);

  if (apiResult === undefined || apiResult.success === false) {
    if (apiResult?.message) {
      notify(false, apiResult.message, t("general.load_failed"));
    }
    return;
  }
  wifiSettings.value = apiResult.data;
  hidePwd.value = true;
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
  scanning.value = true;

  try {
    // ein Scan dauert auf dem ESP32 mehrere Sekunden
    const apiResult = await webConn?.doPostRequest(requestData, 20000);

    alert.value = ""; // clear alert

    if (apiResult === undefined || apiResult.success === false) {
      notify(false, apiResult?.message, t("wifiSettings.scan_failed"));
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
  if (wifiSettings.value == null || saving.value) {
    return;
  }

  const validation = await form.value?.validate();
  if (validation != null && validation.valid === false) {
    notify(false, t("general.invalid_input"));
    return;
  }

  alert.value = "";

  const requestData = {
    command: "SaveWifiSettings",
    data: wifiSettings.value,
  };

  saving.value = true;
  try {
    const result = await webConn?.doPostRequest(requestData);
    if (result === undefined) {
      notify(false);
      return;
    }
    notify(result.success, result.message);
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

onBeforeUnmount(() => {});
</script>

<template>
  <v-container class="pa-0" fluid>
    <v-alert :type="alertType" v-if="alert" closable @click:close="alert = ''">{{ alert }}</v-alert>
    <v-form ref="form" @submit.prevent>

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
          <v-slider v-model="wifiSettings.maxPower" :label='t("wifiSettings.max_wifi_power")' step="1"
            thumb-label="always" max=20 min=10 />
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn color="primary" variant="flat" class="mt-4 mr-2" :loading="saving" :disabled="saving" @click="save"> {{ t("general.save") }} </v-btn>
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
              <v-btn color="primary" variant="tonal" class="mr-5" :loading="scanning" :disabled="scanning" @click="scanForNetworks()">
                {{ t("wifiSettings.scan") }}
              </v-btn>
            </v-toolbar>
          </template>
          <template v-slot:[`item.actions`]="{ item }">
            <v-btn size="small" variant="text" :icon="mdiConnection" :aria-label='t("wifiSettings.connect")' @click="showConnectDialog(item)" />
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
          <v-btn variant="text" @click="connectDialog = false">
            {{ t("general.cancel") }}
          </v-btn>
          <v-btn color="blue-darken-1" variant="text" :loading="saving" :disabled="saving" @click="closeConnectDialog">
            {{ t("wifiSettings.connect") }}
          </v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-snackbar v-model="snackbar" :color="snackbarColor" :timeout="snackbarColor === 'error' ? 8000 : 3000">
      {{ snackbarText }}
      <template v-slot:actions>
        <v-btn variant="text" @click="snackbar = false">{{ t("general.close") }}</v-btn>
      </template>
    </v-snackbar>
  </v-container>
</template>
