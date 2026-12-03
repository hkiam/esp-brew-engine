<script lang="ts" setup>
/*
 * Hinweise eines Plans bearbeiten (z. B. Hopfengaben, Jodprobe).
 * Bezug wählbar: Programmstart, Beginn oder Ende der Haltezeit einer Rast (ref/stepIndex, docs/API.md).
 * Die Liste ist chronologisch nach dem geplanten Zeitpunkt sortiert und zeigt den Zeitpunkt im Klartext.
 */
import NumberField from "@/components/NumberField.vue";
import { boilStepOf, compareNotifications, describeNotificationTime, notificationWarnings, sortSteps } from "@/helpers/notificationText";
import type { IMashStep } from "@/interfaces/IMashStep";
import { type INotification, type NotificationRef, defaultNotification, normalizeNotification } from "@/interfaces/INotification";
import { useAppStore } from "@/store/app";
import { mdiAlertOutline, mdiBellOffOutline, mdiBellOutline, mdiDelete, mdiPlus } from "@mdi/js";
import { type PropType, computed, ref } from "vue";
import { useI18n } from "vue-i18n";

const { t } = useI18n({ useScope: "global" });
const appStore = useAppStore();

// Grenze der Firmware (validateSchedule)
const MAX_MINUTES = 2880;

const props = defineProps({
  label: { type: String, required: false, default: "Notifications" },
  // nur noch aus Kompatibilität (früher Tabelle mit Seiten)
  itemsPerPage: { type: Number, required: false, default: 50 },
  allowNew: { type: Boolean, required: false, default: true },
  // Rasten des Plans: Auswahl des Bezugs, Klartext und Plausibilitätsprüfung
  steps: { type: Array as PropType<Array<IMashStep>>, required: false, default: () => [] },
  // Kochplan: neue Hinweise standardmäßig "x min vor Ende der Kochrast"
  boil: { type: Boolean, required: false, default: false },
});

// notifications as 2-way data with v-model
const notifications = defineModel<Array<INotification>>({ required: true });

const tr = (key: string, named?: Record<string, unknown>) => (named ? t(key, named) : t(key));

const describe = (n: INotification) => describeNotificationTime(tr, normalizeNotification(n), props.steps);
const warningsOf = (n: INotification) => notificationWarnings(tr, normalizeNotification(n), props.steps);

// Anzeige chronologisch nach geplantem Zeitpunkt
const sortedNotifications = computed(() => [...notifications.value].sort((a, b) => compareNotifications(props.steps)(normalizeNotification(a), normalizeNotification(b))));

const refItems = computed(() => [
  { title: t("notificationEditor.ref_start"), value: "start", props: {} },
  { title: t("notificationEditor.ref_step_start"), value: "stepStart", props: { disabled: props.steps.length === 0 } },
  { title: t("notificationEditor.ref_step_end"), value: "stepEnd", props: { disabled: props.steps.length === 0 } },
]);

const stepItems = computed(() =>
  sortSteps(props.steps).map((s, i) => ({
    title: t("notificationEditor.step_item", { nr: i + 1, name: s.name, temp: s.temperature, unit: appStore.tempUnit }),
    value: s.index,
  })),
);

const showNotificationDialog = ref<boolean>(false);
const showNotificationDeleteDialog = ref<boolean>(false);
const editingNotification = ref<INotification>({ ...defaultNotification });
const fTime = ref<number | null>(0);
// Bearbeitet wird eine Kopie; erst "Übernehmen" ersetzt bzw. fügt ein
const editingOriginal = ref<INotification | null>(null);
const deletingNotification = ref<INotification | null>(null);
const notificationForm = ref<any>(null);
// neu aufbauen bei jedem Öffnen (NumberField übernimmt sonst einen leeren Startwert nicht)
const formKey = ref(0);

const nameRules = [(v: any) => (typeof v === "string" && v.trim() !== "") || t("general.required")];

const timeLabel = computed(() => {
  switch (editingNotification.value.ref) {
    case "stepStart":
      return t("notificationEditor.time_after_step_start");
    case "stepEnd":
      return t("notificationEditor.time_before_step_end");
    default:
      return t("notificationEditor.time_from_start");
  }
});

// Vorschau des bearbeiteten Hinweises
const preview = computed<INotification>(() => ({ ...editingNotification.value, timeFromStart: fTime.value ?? 0 }));
const previewWarnings = computed(() => (fTime.value == null ? [] : warningsOf(preview.value)));
const stepMissing = computed(() => editingNotification.value.ref !== "start" && !props.steps.some((s) => s.index === editingNotification.value.stepIndex));

const openDialog = (n: INotification) => {
  editingNotification.value = n;
  fTime.value = n.timeFromStart;
  formKey.value += 1;
  showNotificationDialog.value = true;
};

const closeDialog = () => {
  showNotificationDialog.value = false;
};

const editNotification = (item: INotification) => {
  editingOriginal.value = item;
  openDialog(normalizeNotification({ ...item }));
};

const newNotification = () => {
  editingOriginal.value = null;
  const n: INotification = { ...defaultNotification, name: t("notificationEditor.new_name") };
  // Kochplan: Standard ist "x min vor Ende der Kochrast" (Hopfengaben)
  const boilStep = props.boil ? boilStepOf(props.steps) : null;
  if (boilStep != null) {
    n.ref = "stepEnd";
    n.stepIndex = boilStep.index;
  }
  openDialog(n);
};

const refChanged = (r: NotificationRef) => {
  editingNotification.value.ref = r;
  if (r !== "start" && !props.steps.some((s) => s.index === editingNotification.value.stepIndex)) {
    // sinnvolle Vorbelegung: im Kochplan die Kochrast, sonst die erste Rast
    const fallback = (props.boil ? boilStepOf(props.steps) : null) ?? sortSteps(props.steps)[0];
    if (fallback != null) {
      editingNotification.value.stepIndex = fallback.index;
    }
  }
};

const applyNotification = async () => {
  const result = await notificationForm.value?.validate();
  if (result && result.valid === false) {
    return;
  }
  if (fTime.value == null) {
    return;
  }
  const e = editingNotification.value;
  const edited: INotification = {
    ...e,
    name: e.name.trim(),
    timeFromStart: Math.round(fTime.value),
    stepIndex: e.ref === "start" ? 0 : e.stepIndex,
  };
  if (editingOriginal.value == null) {
    notifications.value = [...notifications.value, edited];
  } else {
    const original = editingOriginal.value;
    notifications.value = notifications.value.map((n) => (n === original ? edited : n));
  }
  showNotificationDialog.value = false;
};

const openNotificationsDeleteDialog = (item: INotification) => {
  deletingNotification.value = item;
  showNotificationDeleteDialog.value = true;
};

const closeDeleteDialog = () => {
  showNotificationDeleteDialog.value = false;
  deletingNotification.value = null;
};

const notificationDeleteItemOk = () => {
  const original = deletingNotification.value;
  notifications.value = notifications.value.filter((s) => s !== original);
  closeDeleteDialog();
};
</script>

<template>
  <div>
    <div class="d-flex align-center mb-2 flex-wrap ga-2">
      <div class="text-subtitle-1 font-weight-bold mr-auto">{{ props.label }}</div>
      <v-btn v-if="allowNew" color="primary" variant="tonal" min-height="44" :prepend-icon="mdiPlus" @click="newNotification()">{{ t("notificationEditor.new_notification") }}</v-btn>
    </div>

    <div v-if="sortedNotifications.length === 0" class="empty text-body-2 text-medium-emphasis">{{ t("notificationEditor.empty") }}</div>

    <div v-for="(item, i) in sortedNotifications" :key="`${item.name}-${i}`" class="n-row">
      <v-icon :icon="item.buzzer ? mdiBellOutline : mdiBellOffOutline" class="text-medium-emphasis" :aria-label="item.buzzer ? t('notificationEditor.buzzer_on') : t('notificationEditor.buzzer_off')" />
      <div class="n-main" role="button" tabindex="0" :aria-label="t('notificationEditor.edit_notification', { name: item.name })" @click="editNotification(item)" @keyup.enter="editNotification(item)">
        <div class="font-weight-medium text-truncate">{{ item.name }}</div>
        <div class="text-body-2">{{ describe(item) }}</div>
        <div v-if="item.message" class="text-caption text-medium-emphasis text-truncate">{{ item.message }}</div>
        <div v-for="w in warningsOf(item)" :key="w" class="text-caption text-warning d-flex align-start">
          <v-icon :icon="mdiAlertOutline" size="14" class="mr-1 mt-1" />{{ w }}
        </div>
      </div>
      <v-btn variant="text" :icon="mdiDelete" :aria-label="t('notificationEditor.delete_named', { name: item.name })" @click="openNotificationsDeleteDialog(item)" />
    </div>

    <v-dialog v-model="showNotificationDialog" max-width="520px" persistent scrollable>
      <v-card>
        <v-card-title class="pt-4">{{ editingOriginal == null ? t("notificationEditor.new_notification") : t("general.edit") }}</v-card-title>
        <v-card-text>
          <v-form :key="formKey" ref="notificationForm" @submit.prevent>
            <v-text-field maxlength="40" v-model="editingNotification.name" :rules="nameRules" :label="t('notificationEditor.name')" class="mb-2" />
            <v-select :model-value="editingNotification.ref" :items="refItems" :label="t('notificationEditor.ref')" class="mb-2" @update:model-value="refChanged" />
            <v-select v-if="editingNotification.ref !== 'start'" v-model="editingNotification.stepIndex" :items="stepItems" :label="t('notificationEditor.step')"
              :error-messages="stepMissing ? t('notificationEditor.warn_missing_step') : ''" class="mb-2" />
            <NumberField v-model="fTime" :min="0" :max="MAX_MINUTES" integer suffix="min" :label="timeLabel" class="mb-2" />

            <v-alert type="info" variant="tonal" density="compact" class="mb-2">
              <div class="font-weight-medium">{{ describe(preview) }}</div>
              <div v-if="editingNotification.ref === 'start'" class="text-caption">{{ t("notificationEditor.start_hint") }}</div>
              <div v-else class="text-caption">{{ t("notificationEditor.step_hint") }}</div>
            </v-alert>
            <v-alert v-for="w in previewWarnings" :key="w" type="warning" variant="tonal" density="compact" class="mb-2">{{ w }}</v-alert>

            <v-switch v-model="editingNotification.buzzer" :label="t('notificationEditor.buzzer')" hide-details class="mb-2" />
            <v-textarea v-model="editingNotification.message" :label="t('notificationEditor.message')" rows="3" auto-grow />
          </v-form>
        </v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" min-height="44" @click="closeDialog">{{ t("general.cancel") }}</v-btn>
          <v-btn color="primary" variant="flat" min-height="44" @click="applyNotification">{{ t("general.apply") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-dialog v-model="showNotificationDeleteDialog" max-width="420px">
      <v-card>
        <v-card-title class="pt-4">{{ t("general.delete_message") }}</v-card-title>
        <v-card-text>{{ deletingNotification?.name }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" min-height="44" @click="closeDeleteDialog">{{ t("general.cancel") }}</v-btn>
          <v-btn color="error" variant="flat" min-height="44" @click="notificationDeleteItemOk">{{ t("general.delete") }}</v-btn>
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
  padding: 6px 2px 6px 12px;
  border: 1px solid rgba(var(--v-border-color), var(--v-border-opacity));
  border-radius: 12px;
  margin-bottom: 8px;
  background: rgb(var(--v-theme-surface));
}
.n-main {
  flex: 1;
  min-width: 0;
  min-height: 44px;
  cursor: pointer;
}
.empty {
  padding: 16px;
  border: 1px dashed rgba(var(--v-border-color), 0.2);
  border-radius: 12px;
  text-align: center;
}
</style>
