<script lang="ts" setup>
import NumberField from "@/components/NumberField.vue";
import { apiErrorText } from "@/helpers/apiErrors";
import WebConn from "@/helpers/webConn";
import { IHeater } from "@/interfaces/IHeater";
import { useLiveStore } from "@/store/live";
import { mdiDelete, mdiPencil } from "@mdi/js";
import { computed, inject, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t, te } = useI18n({ useScope: "global" });
const live = useLiveStore();

const webConn = inject<WebConn>("webConn");

// Grenzen wie in der Firmware (heater.h: preference uint8_t, watt uint16_t; Pin 0 ist für Heizungen ungültig)
const PIN_MIN = 1;
const PIN_MAX = 48;
const PREF_MAX = 255;
const WATT_MAX = 65535;

const HeaterConfigs = ref<Array<IHeater>>([]);

const tableHeaders = computed(() => [
  { title: t("heaterSettings.name"), key: "name", align: "start" },
  { title: t("heaterSettings.pin"), key: "pinNr", align: "start" },
  { title: t("heaterSettings.preference"), key: "preference", align: "start" },
  { title: t("heaterSettings.power"), key: "watt", align: "start" },
  { title: t("heaterSettings.use_for_mash"), key: "useForMash", align: "end" },
  { title: t("heaterSettings.use_for_boil"), key: "useForBoil", align: "end" },
  { title: t("heaterSettings.actions"), key: "actions", align: "end", sortable: false },
] as Array<any>);

const loading = ref<boolean>(false);
const loaded = ref<boolean>(false);
const loadError = ref<string>("");
const saving = ref<boolean>(false);
const saveError = ref<string>("");
const dirty = ref<boolean>(false);

const snackbar = ref<boolean>(false);
const snackbarText = ref<string>("");

// Bearbeitungsformular: Zahlen sind gültig oder null
interface IHeaterForm {
  id: number;
  name: string;
  pinNr: number | null;
  preference: number | null;
  watt: number | null;
  useForMash: boolean;
  useForBoil: boolean;
}

const dialog = ref<boolean>(false);
const dialogDelete = ref<boolean>(false);
const isNew = ref<boolean>(false);
const editForm = ref<IHeaterForm>({ id: 0, name: "", pinNr: null, preference: 0, watt: null, useForMash: true, useForBoil: true });
const editFormRef = ref<any>(null);
const deleteId = ref<number>(0);

const getData = async () => {
  loading.value = true;
  loadError.value = "";
  try {
    const apiResult = await webConn?.doPostRequest({ command: "GetHeaterSettings", data: null });
    if (apiResult === undefined || apiResult.success === false || !Array.isArray(apiResult.data)) {
      loadError.value = apiErrorText(t, te, apiResult, "general.load_failed");
      return;
    }
    HeaterConfigs.value = apiResult.data;
    loaded.value = true;
    dirty.value = false;
  } finally {
    loading.value = false;
  }
};

onMounted(() => {
  getData();
});

const newItem = () => {
  const maxId = HeaterConfigs.value.reduce((m, h) => Math.max(m, h.id), 0);
  isNew.value = true;
  // Pin und Leistung bewusst leer: müssen eingetragen werden (nie 0 senden)
  editForm.value = { id: maxId + 1, name: t("heaterSettings.new_heater"), pinNr: null, preference: 0, watt: null, useForMash: true, useForBoil: true };
  dialog.value = true;
};

const editItem = (item: IHeater) => {
  isNew.value = false;
  editForm.value = { ...item };
  dialog.value = true;
};

const applyEdit = async () => {
  const validation = await editFormRef.value?.validate();
  const f = editForm.value;
  if ((validation != null && validation.valid === false) || f.pinNr == null || f.preference == null || f.watt == null) {
    return;
  }
  const heater: IHeater = { id: f.id, name: f.name, pinNr: f.pinNr, preference: f.preference, watt: f.watt, useForMash: f.useForMash, useForBoil: f.useForBoil };
  if (isNew.value) {
    HeaterConfigs.value.push(heater);
  } else {
    const idx = HeaterConfigs.value.findIndex((h) => h.id === f.id);
    if (idx >= 0) {
      HeaterConfigs.value[idx] = heater;
    }
  }
  dirty.value = true;
  dialog.value = false;
};

const openDeleteDialog = (item: IHeater) => {
  deleteId.value = item.id;
  dialogDelete.value = true;
};

const deleteItemOk = () => {
  HeaterConfigs.value = HeaterConfigs.value.filter((s) => s.id !== deleteId.value);
  dirty.value = true;
  dialogDelete.value = false;
};

const heaterValid = (h: IHeater) =>
  Number.isInteger(h.pinNr) && h.pinNr >= PIN_MIN && h.pinNr <= PIN_MAX &&
  Number.isInteger(h.preference) && h.preference >= 0 && h.preference <= PREF_MAX &&
  Number.isInteger(h.watt) && h.watt > 0 && h.watt <= WATT_MAX;

const save = async () => {
  if (saving.value || !loaded.value) {
    return;
  }
  saveError.value = "";

  if (!HeaterConfigs.value.every(heaterValid)) {
    saveError.value = t("general.invalid_input");
    return;
  }
  // zwei Heizungen am selben Ausgang würden sich gegenseitig schalten
  const pins = HeaterConfigs.value.map((h) => h.pinNr);
  const duplicates = [...new Set(pins.filter((p, i) => pins.indexOf(p) !== i))];
  if (duplicates.length > 0) {
    saveError.value = t("heaterSettings.duplicate_pins", { pins: duplicates.join(", ") });
    return;
  }

  saving.value = true;
  try {
    const result = await webConn?.doPostRequest({ command: "SaveHeaterSettings", data: HeaterConfigs.value });
    if (result === undefined || !result.success) {
      saveError.value = apiErrorText(t, te, result, "general.save_failed");
      return;
    }
    dirty.value = false;
    snackbarText.value = t("general.saved");
    snackbar.value = true;
    // von der Firmware normalisierte Liste (Ids, Reihenfolge) neu laden
    await getData();
  } finally {
    saving.value = false;
  }
};
</script>

<template><v-container class="pa-0" fluid>
  <!-- Betriebssicherheit: die Firmware lehnt das Speichern während eines Laufs ab -->
  <v-alert v-if="live.running" type="warning" class="mb-4">{{ t("general.locked_while_running") }}</v-alert>

  <v-alert v-if="loadError" type="error" class="mb-4" :title="t('general.load_failed')">
    <div>{{ loadError }}</div>
    <v-btn class="mt-3 touch-target" variant="outlined" :loading="loading" @click="getData">{{ t("settingsPage.reload") }}</v-btn>
  </v-alert>

  <v-alert v-if="saveError" type="error" class="mb-4" closable :title="t('general.save_failed')" @click:close="saveError = ''">
    <div class="pre-line">{{ saveError }}</div>
  </v-alert>

  <v-data-table :headers="tableHeaders" :items="HeaterConfigs" :loading="loading" density="compact" item-value="id">
    <template v-slot:top>
      <v-toolbar density="compact" class="flex-wrap">
        <v-toolbar-title>{{ t('heaterSettings.heater_configurations') }}</v-toolbar-title>
        <v-spacer />
        <v-btn color="primary" variant="tonal" class="mr-2 touch-target" :disabled="!loaded" @click="newItem()">
          {{ t('heaterSettings.new_heater') }}
        </v-btn>
        <v-btn color="primary" variant="tonal" class="mr-2 touch-target" :loading="loading" @click="getData()">
          {{ t('general.refresh') }}
        </v-btn>
      </v-toolbar>
    </template>
    <template v-slot:[`item.actions`]="{ item }">
      <div class="d-flex justify-end">
        <v-btn icon variant="text" :aria-label="t('heaterSettings.edit_aria', { name: item.name })" :title="t('general.edit')" @click="editItem(item)">
          <v-icon :icon="mdiPencil" />
        </v-btn>
        <v-btn icon variant="text" :aria-label="t('heaterSettings.delete_aria', { name: item.name })" :title="t('general.delete')" @click="openDeleteDialog(item)">
          <v-icon :icon="mdiDelete" />
        </v-btn>
      </div>
    </template>
    <template v-slot:[`item.useForMash`]="{ item }">
      <v-checkbox-btn class="align-right justify-center" :model-value="item.useForMash" disabled :aria-label="t('heaterSettings.use_for_mash')" />
    </template>
    <template v-slot:[`item.useForBoil`]="{ item }">
      <v-checkbox-btn class="align-right justify-center" :model-value="item.useForBoil" disabled :aria-label="t('heaterSettings.use_for_boil')" />
    </template>
  </v-data-table>

  <v-alert v-if="dirty" type="info" variant="tonal" density="compact" class="mt-4">{{ t("heaterSettings.unsaved_hint") }}</v-alert>

  <v-btn color="primary" variant="flat" class="mt-4 mr-2 touch-target" :loading="saving" :disabled="saving || !loaded || live.running" @click="save">
    {{ t('general.save') }}
  </v-btn>

  <v-dialog v-model="dialog" max-width="500px">
    <v-card>
      <v-toolbar density="compact" color="dialog-header">
        <v-toolbar-title>{{ isNew ? t('heaterSettings.new_heater') : t('general.edit') }}</v-toolbar-title>
      </v-toolbar>

      <v-card-text>
        <v-form ref="editFormRef" @submit.prevent>
          <v-text-field v-model="editForm.name" :label="t('heaterSettings.name')" class="mb-2" />
          <NumberField v-model="editForm.pinNr" :min="PIN_MIN" :max="PIN_MAX" integer :label="t('heaterSettings.pin')"
            :hint="t('heaterSettings.pin_hint')" persistent-hint class="mb-2" />
          <NumberField v-model="editForm.preference" :min="0" :max="PREF_MAX" integer :label="t('heaterSettings.preference')"
            :hint="t('heaterSettings.preference_hint')" persistent-hint class="mb-2" />
          <NumberField v-model="editForm.watt" :min="0" min-exclusive :max="WATT_MAX" integer :label="t('heaterSettings.power')" suffix="W"
            :hint="t('heaterSettings.power_hint')" persistent-hint class="mb-2" />
          <v-switch v-model="editForm.useForMash" :label="t('heaterSettings.use_for_mash')" color="orange" />
          <v-switch v-model="editForm.useForBoil" :label="t('heaterSettings.use_for_boil')" color="red" />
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

  <v-snackbar v-model="snackbar" color="success" :timeout="3000">
    {{ snackbarText }}
    <template v-slot:actions>
      <v-btn variant="text" class="touch-target" @click="snackbar = false">{{ t('general.close') }}</v-btn>
    </template>
  </v-snackbar>
</v-container></template>

<style scoped>
.touch-target {
  min-height: 44px;
  min-width: 44px;
}

.pre-line {
  white-space: pre-line;
}
</style>
