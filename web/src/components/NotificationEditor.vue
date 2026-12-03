<script lang="ts" setup>
import { INotification, defaultNotification } from "@/interfaces/INotification";
import { mdiBellOutline, mdiBellOffOutline, mdiDelete, mdiPlus } from "@mdi/js";
import { computed, ref, watch } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const props = defineProps({
  label: { type: String, required: false, default: "Notifications" },
  itemsPerPage: { type: Number, required: false, default: 50 },
  allowNew: { type: Boolean, required: false, default: true },
});

// notifications as 2-way data with v-model
const notifications = defineModel<Array<INotification>>({ required: true });

const itemsPerPage = ref<number>(props.itemsPerPage);
watch(
  () => props.itemsPerPage,
  () => {
    itemsPerPage.value = props.itemsPerPage;
  },
);

const allowNew = ref<boolean>(props.allowNew);
watch(
  () => props.allowNew,
  () => {
    allowNew.value = props.allowNew;
  },
);


// Anzeige nach Zeitpunkt sortiert
const sortedNotifications = computed(() => [...notifications.value].sort((a, b) => a.timeFromStart - b.timeFromStart));

const showNotificationDialog = ref<boolean>(false);
const showNotificationDeleteDialog = ref<boolean>(false);
const editingNotification = ref<INotification>({ ...defaultNotification });
// Bearbeitet wird eine Kopie; erst "Übernehmen" ersetzt bzw. fügt ein (früher direkt am Objekt,
// neue Hinweise standen schon beim Öffnen in der Liste)
const editingOriginal = ref<INotification | null>(null);
const notificationForm = ref<any>(null);

const timeRules = [
  (v: any) => (v !== "" && v != null && Number.isFinite(Number(v))) || t("general.required"),
  (v: any) => (Number(v) >= 0 && Number(v) <= 2880) || t("general.value_range", { min: 0, max: 2880 }),
];
const nameRules = [(v: any) => (typeof v === "string" && v.trim() !== "") || t("general.required")];

const closeDialog = async () => {
  showNotificationDialog.value = false;
};

const closeDeleteDialog = async () => {
  showNotificationDeleteDialog.value = false;
};

const editNotification = async (item: INotification) => {
  editingOriginal.value = item;
  editingNotification.value = { ...item };
  showNotificationDialog.value = true;
};

const newNotification = async () => {
  editingOriginal.value = null;
  editingNotification.value = { ...defaultNotification };
  showNotificationDialog.value = true;
};

const applyNotification = async () => {
  const result = await notificationForm.value?.validate();
  if (result && result.valid === false) {
    return;
  }
  const edited = { ...editingNotification.value, timeFromStart: Math.round(Number(editingNotification.value.timeFromStart)) };
  if (editingOriginal.value == null) {
    notifications.value.push(edited);
  } else {
    const original = editingOriginal.value;
    notifications.value = notifications.value.map((n) => (n === original ? edited : n));
  }
  showNotificationDialog.value = false;
};

const openNotificationsDeleteDialog = async (item: INotification) => {
  editingOriginal.value = item;
  editingNotification.value = { ...item };
  showNotificationDeleteDialog.value = true;
};

const notificationDeleteItemOk = async () => {
  const original = editingOriginal.value;
  notifications.value = notifications.value.filter((s) => s !== original);

  closeDeleteDialog();
};
</script>

<template>
  <div>
    <div class="d-flex align-center mb-2">
      <div class="text-subtitle-1 font-weight-bold mr-auto">{{ props.label }}</div>
      <v-btn v-if="allowNew" color="primary" variant="tonal" :prepend-icon="mdiPlus" @click="newNotification()">{{ t("notificationEditor.new_notification") }}</v-btn>
    </div>

    <div v-if="sortedNotifications.length === 0" class="empty text-body-2 text-medium-emphasis">{{ t("notificationEditor.empty") }}</div>

    <div v-for="(item, i) in sortedNotifications" :key="`${item.name}-${i}`" class="n-row">
      <v-icon :icon="item.buzzer ? mdiBellOutline : mdiBellOffOutline" class="text-medium-emphasis" />
      <div class="n-main" role="button" tabindex="0" @click="editNotification(item)" @keyup.enter="editNotification(item)">
        <div class="d-flex align-baseline">
          <span class="font-weight-medium text-truncate mr-auto">{{ item.name }}</span>
          <span class="tabular font-weight-bold ml-2">+{{ item.timeFromStart }} min</span>
        </div>
        <div v-if="item.message" class="text-caption text-medium-emphasis text-truncate">{{ item.message }}</div>
      </div>
      <v-btn size="small" variant="text" :icon="mdiDelete" :aria-label="t('general.delete')" @click="openNotificationsDeleteDialog(item)" />
    </div>

    <v-dialog v-model="showNotificationDialog" max-width="500px" persistent>
      <v-card>
        <v-card-title class="pt-4">{{ editingOriginal == null ? t("notificationEditor.new_notification") : t("general.edit") }}</v-card-title>
        <v-card-text>
          <v-form ref="notificationForm" @submit.prevent>
            <v-text-field maxlength="25" v-model="editingNotification.name" :rules="nameRules" :label="t('notificationEditor.name')" class="mb-2" />
            <v-text-field type="number" inputmode="numeric" v-model.number="editingNotification.timeFromStart" :rules="timeRules" min="0" max="2880" suffix="min"
              :label="t('notificationEditor.time_from_start')" class="mb-2" />
            <v-switch v-model="editingNotification.buzzer" :label="t('notificationEditor.buzzer')" hide-details class="mb-2" />
            <v-textarea v-model="editingNotification.message" :label="t('notificationEditor.message')" rows="3" auto-grow />
          </v-form>
        </v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" @click="closeDialog">{{ t("general.cancel") }}</v-btn>
          <v-btn color="primary" variant="flat" @click="applyNotification">{{ t("general.apply") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-dialog v-model="showNotificationDeleteDialog" max-width="420px">
      <v-card>
        <v-card-title class="pt-4">{{ t("general.delete_message") }}</v-card-title>
        <v-card-text>{{ editingNotification.name }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" @click="closeDeleteDialog">{{ t("general.cancel") }}</v-btn>
          <v-btn color="error" variant="flat" @click="notificationDeleteItemOk">{{ t("general.delete") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>
  </div>
</template>

<style scoped>
.n-row {
  display: flex;
  align-items: center;
  gap: 12px;
  padding: 10px 4px 10px 12px;
  border: 1px solid rgba(var(--v-border-color), var(--v-border-opacity));
  border-radius: 12px;
  margin-bottom: 8px;
  background: rgb(var(--v-theme-surface));
}
.n-main {
  flex: 1;
  min-width: 0;
  cursor: pointer;
}
.empty {
  padding: 16px;
  border: 1px dashed rgba(var(--v-border-color), 0.2);
  border-radius: 12px;
  text-align: center;
}
</style>
