<script lang="ts" setup>
import TemperatureScale from "@/enums/TemperatureScale";
import { IMashStep, defaultMashStep } from "@/interfaces/IMashStep";
import { useAppStore } from "@/store/app";
import { mdiChevronDown, mdiChevronUp, mdiDelete, mdiPlus } from "@mdi/js";
import { computed, ref, watch } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const appStore = useAppStore();

// Grenze der Firmware (validateSchedule): max. 30 Schritte je Plan
const MAX_STEPS = 30;
const MAX_MINUTES = 1440;

const props = defineProps({
  label: { type: String, required: false, default: "Steps" },
  itemsPerPage: { type: Number, required: false, default: 50 },
  allowNew: { type: Boolean, required: false, default: true },
});

// steps as 2-way data with v-model
const steps = defineModel<Array<IMashStep>>({ required: true });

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

// Temperaturgrenze je nach Einheit des Geräts (wie in der Firmware geprüft)
const maxTemp = computed(() => (appStore.temperatureScale === TemperatureScale.Fahrenheit ? 230 : 110));
const tooManySteps = computed(() => steps.value.length > MAX_STEPS);
const maxStepsReached = computed(() => steps.value.length >= MAX_STEPS);


const showStepDialog = ref<boolean>(false);
const showStepDeleteDialog = ref<boolean>(false);

// bearbeitet wird immer eine Kopie; erst "Speichern" übernimmt sie in die Liste
const editingStep = ref<IMashStep>({ ...defaultMashStep });
// Original des bearbeiteten Schritts (null = neuer Schritt, wird erst beim Speichern eingefügt)
const originalStep = ref<IMashStep | null>(null);
const deletingStep = ref<IMashStep | null>(null);
const stepForm = ref<any>(null);

const cloneStep = (step: IMashStep): IMashStep => JSON.parse(JSON.stringify(step));

const numberRange = (min: number, max: number) => (v: any) => {
  if (v === "" || v === null || v === undefined) {
    return t("general.required");
  }
  const n = Number(v);
  return (Number.isFinite(n) && n >= min && n <= max) || t("general.value_range", { min, max });
};

const indexRule = (v: any) => (v !== "" && v !== null && Number.isInteger(Number(v)) && Number(v) >= 0) || t("stepEditor.index_invalid");
const nameRule = (v: any) => (v != null && String(v).trim() !== "") || t("general.required");

const closeDialog = async () => {
  showStepDialog.value = false;
  originalStep.value = null;
};

const closeDeleteDialog = async () => {
  showStepDeleteDialog.value = false;
  deletingStep.value = null;
};

const editStep = async (item: IMashStep) => {
  originalStep.value = item;
  editingStep.value = cloneStep(item);
  showStepDialog.value = true;
};

const newStep = async () => {
  if (maxStepsReached.value) {
    return;
  }

  const step = { ...defaultMashStep, name: t("stepEditor.new_step") };

  // increment index if there are already steps, otherwise default 0 is ok
  if (steps.value.length > 0) {
    step.index = Math.max(...steps.value.map((s) => s.index)) + 1;
  }

  // noch nicht einfügen: erst beim Speichern (Abbrechen hinterlässt sonst einen leeren Schritt)
  originalStep.value = null;
  editingStep.value = step;
  showStepDialog.value = true;
};

const saveStep = async () => {
  const validation = await stepForm.value?.validate();
  if (validation != null && validation.valid === false) {
    return;
  }

  const e = editingStep.value;
  const step: IMashStep = {
    ...e,
    index: Math.round(Number(e.index)),
    name: String(e.name).trim(),
    temperature: Number(e.temperature),
    // Zeiten speichert die Firmware als ganze Minuten
    stepTime: Math.round(Number(e.stepTime)),
    time: Math.round(Number(e.time)),
  };

  if (originalStep.value == null) {
    steps.value = [...steps.value, step];
  } else {
    const original = originalStep.value;
    steps.value = steps.value.map((s) => (s === original ? step : s));
  }

  closeDialog();
};

// Anzeige nach Index sortiert; Verschieben tauscht die Indizes zweier Nachbarn
const sortedSteps = computed(() => [...steps.value].sort((a, b) => a.index - b.index));
const moveStep = (pos: number, dir: number) => {
  const list = sortedSteps.value;
  const a = list[pos];
  const b = list[pos + dir];
  if (a == null || b == null) {
    return;
  }
  const ia = a.index;
  const ib = b.index === ia ? ia + dir : b.index;
  steps.value = steps.value.map((s) => (s === a ? { ...s, index: ib } : s === b ? { ...s, index: ia } : s));
};

const openStepsDeleteDialog = async (item: IMashStep) => {
  deletingStep.value = item;
  showStepDeleteDialog.value = true;
};

const stepDeleteItemOk = async () => {
  const toDelete = deletingStep.value;
  steps.value = steps.value.filter((s) => s !== toDelete);

  closeDeleteDialog();
};
</script>

<template>
  <div>
    <v-alert v-if="tooManySteps" type="warning" density="compact" class="mb-2">{{ t("stepEditor.too_many_steps", { max: MAX_STEPS }) }}</v-alert>
    <div class="d-flex align-center mb-2">
      <div class="text-subtitle-1 font-weight-bold mr-auto">{{ props.label }}</div>
      <span v-if="allowNew && maxStepsReached" class="text-caption mr-3">{{ t("stepEditor.max_steps_reached", { max: MAX_STEPS }) }}</span>
      <v-btn v-if="allowNew" color="primary" variant="tonal" :prepend-icon="mdiPlus" :disabled="maxStepsReached" @click="newStep()">{{ t("stepEditor.new_step") }}</v-btn>
    </div>

    <div v-if="sortedSteps.length === 0" class="empty text-body-2 text-medium-emphasis">{{ t("stepEditor.empty") }}</div>

    <div v-for="(item, i) in sortedSteps" :key="`${item.index}-${i}`" class="step-row">
      <div class="step-num">{{ i + 1 }}</div>
      <div class="step-main" role="button" tabindex="0" @click="editStep(item)" @keyup.enter="editStep(item)">
        <div class="d-flex align-baseline">
          <span class="font-weight-medium text-truncate mr-auto">{{ item.name }}</span>
          <span class="tabular font-weight-bold ml-2">{{ item.temperature }} {{ appStore.tempUnit }}</span>
        </div>
        <div class="text-caption text-medium-emphasis tabular">
          <template v-if="item.stepTime > 0">{{ t("control.ramp_min", { n: item.stepTime }) }} · </template>{{ t("control.hold_min", { n: item.time }) }}
          <template v-if="item.extendStepTimeIfNeeded"> · {{ t("stepEditor.extend_short") }}</template>
          <template v-if="item.allowBoost"> · Boost</template>
        </div>
      </div>
      <div class="step-move">
        <v-btn size="x-small" variant="text" :icon="mdiChevronUp" :disabled="i === 0" :aria-label="t('stepEditor.move_up')" @click="moveStep(i, -1)" />
        <v-btn size="x-small" variant="text" :icon="mdiChevronDown" :disabled="i === sortedSteps.length - 1" :aria-label="t('stepEditor.move_down')" @click="moveStep(i, 1)" />
      </div>
      <v-btn size="small" variant="text" :icon="mdiDelete" :aria-label="t('general.delete')" @click="openStepsDeleteDialog(item)" />
    </div>

    <v-dialog v-model="showStepDialog" max-width="500px" persistent>
      <v-card>
        <v-card-title class="pt-4">{{ originalStep == null ? t('stepEditor.new_step') : t('general.edit') }}</v-card-title>

        <v-card-text>
          <v-form ref="stepForm" @submit.prevent>
            <v-container>
              <v-row>
                <v-text-field type="number" min="0" step="1" v-model.number="editingStep.index" :label='t("stepEditor.index")' :rules="[indexRule]" />
              </v-row>
              <v-row>
                <v-text-field v-model="editingStep.name" :label='t("stepEditor.name")' :rules="[nameRule]" />
              </v-row>
              <v-row>
                <v-text-field type="number" min="0" :max="maxTemp" step="0.5" v-model.number="editingStep.temperature"
                  :label="`${t('stepEditor.temperature')} ${appStore.tempUnit}`" :rules="[numberRange(0, maxTemp)]" />
              </v-row>
              <v-row>
                <v-text-field type="number" min="0" :max="MAX_MINUTES" step="1" v-model.number="editingStep.stepTime" :label='t("stepEditor.step_time")'
                  :rules="[numberRange(0, MAX_MINUTES)]" />
              </v-row>
              <v-row>
                <v-checkbox v-model="editingStep.extendStepTimeIfNeeded" :label='t("stepEditor.extend_step_time")' hide-details />
              </v-row>
              <v-row>
                <v-checkbox v-model="editingStep.allowBoost" :label='t("stepEditor.allow_boost")' hide-details />
              </v-row>
              <v-row>
                <v-text-field type="number" min="0" :max="MAX_MINUTES" step="1" v-model.number="editingStep.time" :label='t("stepEditor.hold_time")'
                  :rules="[numberRange(0, MAX_MINUTES)]" />
              </v-row>
            </v-container>
          </v-form>
        </v-card-text>

        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" @click="closeDialog">
            {{ t('general.cancel') }}
          </v-btn>
          <v-btn color="primary" variant="flat" @click="saveStep">
            {{ t('general.apply') }}
          </v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-dialog v-model="showStepDeleteDialog" max-width="500px">
      <v-card>
        <v-card-title class="text-h5">{{ t('general.delete_message') }}</v-card-title>
        <v-card-text v-if="deletingStep != null">{{ deletingStep.name }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" @click="closeDeleteDialog">{{ t('general.cancel') }}</v-btn>
          <v-btn color="red" variant="text" @click="stepDeleteItemOk">{{ t('general.delete') }}</v-btn>
          <v-spacer />
        </v-card-actions>
      </v-card>
    </v-dialog>
  </div>
</template>

<style scoped>
.step-row {
  display: flex;
  align-items: center;
  gap: 10px;
  padding: 6px 2px 6px 10px;
  border: 1px solid rgba(var(--v-border-color), var(--v-border-opacity));
  border-radius: 12px;
  margin-bottom: 8px;
  background: rgb(var(--v-theme-surface));
}
.step-num {
  width: 28px;
  height: 28px;
  flex: none;
  border-radius: 50%;
  display: flex;
  align-items: center;
  justify-content: center;
  font-weight: 700;
  font-size: 0.85rem;
  background: rgba(var(--v-theme-primary), 0.15);
  color: rgb(var(--v-theme-primary));
}
.step-main {
  flex: 1;
  min-width: 0;
  cursor: pointer;
}
.step-move {
  display: flex;
  flex-direction: column;
  flex: none;
}
.step-main .tabular {
  white-space: nowrap;
}
.empty {
  padding: 16px;
  border: 1px dashed rgba(var(--v-border-color), 0.2);
  border-radius: 12px;
  text-align: center;
}
</style>
