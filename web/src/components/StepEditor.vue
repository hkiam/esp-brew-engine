<script lang="ts" setup>
/*
 * Rasten eines Plans bearbeiten. Bearbeitet wird immer eine Kopie im Dialog; erst "Übernehmen"
 * schreibt sie in die Liste. Zahlen laufen über NumberField (leer/ungültig wird nie 0).
 * Ändert sich der Index einer Rast (Verschieben, Indexfeld), meldet "reindex" die Zuordnung
 * alt -> neu, damit Hinweise mit Bezug auf eine Rast (stepIndex) mitwandern können.
 */
import NumberField from "@/components/NumberField.vue";
import TemperatureScale from "@/enums/TemperatureScale";
import { maxTargetFor } from "@/helpers/number";
import { type IMashStep, type PumpMode, defaultMashStep, normalizeMashStep } from "@/interfaces/IMashStep";
import { useAppStore } from "@/store/app";
import { mdiAlertOutline, mdiChevronDown, mdiChevronUp, mdiDelete, mdiPlus } from "@mdi/js";
import { computed, ref } from "vue";
import { useI18n } from "vue-i18n";

const { t } = useI18n({ useScope: "global" });

const appStore = useAppStore();

// Grenze der Firmware (validateSchedule): max. 30 Schritte je Plan
const MAX_STEPS = 30;
const MAX_MINUTES = 1440;
const MAX_INDEX = 999;

const props = defineProps({
  label: { type: String, required: false, default: "Steps" },
  // nur noch aus Kompatibilität (früher Tabelle mit Seiten)
  itemsPerPage: { type: Number, required: false, default: 50 },
  allowNew: { type: Boolean, required: false, default: true },
});

const emit = defineEmits<{
  // Zuordnung alter Index -> neuer Index
  reindex: [map: Record<number, number>];
}>();

// steps as 2-way data with v-model
const steps = defineModel<Array<IMashStep>>({ required: true });

// Temperaturgrenze je nach Einheit des Geräts (wie in der Firmware geprüft)
const fahrenheit = computed(() => appStore.temperatureScale === TemperatureScale.Fahrenheit);
const maxTemp = computed(() => maxTargetFor(fahrenheit.value));
const tooManySteps = computed(() => steps.value.length > MAX_STEPS);
const maxStepsReached = computed(() => steps.value.length >= MAX_STEPS);

const pumpItems = computed(() => [
  { title: t("stepEditor.pump_keep"), value: "keep" },
  { title: t("stepEditor.pump_on"), value: "on" },
  { title: t("stepEditor.pump_off"), value: "off" },
]);
const pumpLabel = (p: PumpMode) => pumpItems.value.find((i) => i.value === p)?.title ?? p;

// Rastzeit läuft schon während des Aufheizens (Aufheizzeit > 0 ohne "erst ab Erreichen")
const holdRunsWhileHeating = (s: Pick<IMashStep, "stepTime" | "extendStepTimeIfNeeded">) => (Number(s.stepTime) || 0) > 0 && !s.extendStepTimeIfNeeded;

const showStepDialog = ref<boolean>(false);
const showStepDeleteDialog = ref<boolean>(false);

// bearbeitet wird immer eine Kopie; erst "Übernehmen" übernimmt sie in die Liste
const editingStep = ref<IMashStep>({ ...defaultMashStep });
// Zahlenfelder getrennt (null = leer/ungültig)
const fIndex = ref<number | null>(0);
const fTemperature = ref<number | null>(null);
const fStepTime = ref<number | null>(0);
const fTime = ref<number | null>(0);
const fStrike = ref<number | null>(null);
// Original des bearbeiteten Schritts (null = neuer Schritt, wird erst beim Übernehmen eingefügt)
const originalStep = ref<IMashStep | null>(null);
const deletingStep = ref<IMashStep | null>(null);
const stepForm = ref<any>(null);
// neu aufbauen bei jedem Öffnen: NumberField übernimmt einen leeren Startwert (null) sonst nicht
const formKey = ref(0);

const nameRule = (v: any) => (v != null && String(v).trim() !== "") || t("general.required");

const indexError = computed(() => {
  if (fIndex.value == null) {
    return "";
  }
  const taken = steps.value.some((s) => s !== originalStep.value && s.index === fIndex.value);
  return taken ? t("stepEditor.index_taken") : "";
});

// Einmaischtemperatur: 0/leer = keine; sonst über der Rasttemperatur (Bereich prüft NumberField)
const strikeError = computed(() => {
  if (!editingStep.value.waitForConfirm || fStrike.value == null || fStrike.value === 0 || fTemperature.value == null) {
    return "";
  }
  return fStrike.value > fTemperature.value ? "" : t("stepEditor.strike_below_rest");
});

const dialogWarning = computed(() => holdRunsWhileHeating({ stepTime: fStepTime.value ?? 0, extendStepTimeIfNeeded: editingStep.value.extendStepTimeIfNeeded }));

const openDialog = (step: IMashStep) => {
  editingStep.value = step;
  fIndex.value = step.index;
  fTemperature.value = step.temperature > 0 ? step.temperature : null;
  fStepTime.value = step.stepTime;
  fTime.value = step.time;
  fStrike.value = step.strikeTemp > 0 ? step.strikeTemp : null;
  formKey.value += 1;
  showStepDialog.value = true;
};

const closeDialog = () => {
  showStepDialog.value = false;
  originalStep.value = null;
};

const editStep = (item: IMashStep) => {
  originalStep.value = item;
  openDialog(normalizeMashStep(JSON.parse(JSON.stringify(item))));
};

const newStep = () => {
  if (maxStepsReached.value) {
    return;
  }
  // increment index if there are already steps, otherwise default 0 is ok
  const index = steps.value.length > 0 ? Math.max(...steps.value.map((s) => s.index)) + 1 : 0;
  // noch nicht einfügen: erst beim Übernehmen (Abbrechen hinterlässt sonst einen leeren Schritt)
  originalStep.value = null;
  openDialog({ ...defaultMashStep, index, name: t("stepEditor.new_step"), temperature: 0 });
};

const saveStep = async () => {
  const validation = await stepForm.value?.validate();
  if (validation != null && validation.valid === false) {
    return;
  }
  if (indexError.value !== "" || strikeError.value !== "") {
    return;
  }
  // NumberField liefert bei gültiger Eingabe immer eine Zahl; null hier nur bei leerem optionalem Feld
  if (fIndex.value == null || fTemperature.value == null || fStepTime.value == null || fTime.value == null) {
    return;
  }

  const e = editingStep.value;
  const step: IMashStep = {
    ...e,
    index: Math.round(fIndex.value),
    name: String(e.name).trim(),
    temperature: Math.round(fTemperature.value * 10) / 10,
    // Zeiten speichert die Firmware als ganze Minuten
    stepTime: Math.round(fStepTime.value),
    time: Math.round(fTime.value),
    // Einmaischtemperatur nur zusammen mit "auf Bestätigung warten"
    strikeTemp: e.waitForConfirm && fStrike.value != null ? Math.round(fStrike.value * 10) / 10 : 0,
  };

  const original = originalStep.value;
  if (original == null) {
    steps.value = [...steps.value, step];
  } else {
    steps.value = steps.value.map((s) => (s === original ? step : s));
    if (original.index !== step.index) {
      emit("reindex", { [original.index]: step.index });
    }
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
  emit("reindex", ia === b.index ? { [ia]: ib } : { [ia]: ib, [b.index]: ia });
};

const openStepsDeleteDialog = () => {
  if (originalStep.value == null) {
    return;
  }
  deletingStep.value = originalStep.value;
  showStepDeleteDialog.value = true;
};

const closeDeleteDialog = () => {
  showStepDeleteDialog.value = false;
  deletingStep.value = null;
};

const stepDeleteItemOk = () => {
  const toDelete = deletingStep.value;
  steps.value = steps.value.filter((s) => s !== toDelete);
  closeDeleteDialog();
  closeDialog();
};
</script>

<template>
  <div>
    <v-alert v-if="tooManySteps" type="warning" density="compact" class="mb-2">{{ t("stepEditor.too_many_steps", { max: MAX_STEPS }) }}</v-alert>
    <div class="d-flex align-center mb-2 flex-wrap ga-2">
      <div class="text-subtitle-1 font-weight-bold mr-auto">{{ props.label }}</div>
      <span v-if="allowNew && maxStepsReached" class="text-caption">{{ t("stepEditor.max_steps_reached", { max: MAX_STEPS }) }}</span>
      <v-btn v-if="allowNew" color="primary" variant="tonal" min-height="44" :prepend-icon="mdiPlus" :disabled="maxStepsReached" @click="newStep()">{{ t("stepEditor.new_step") }}</v-btn>
    </div>

    <div v-if="sortedSteps.length === 0" class="empty text-body-2 text-medium-emphasis">{{ t("stepEditor.empty") }}</div>

    <div v-for="(item, i) in sortedSteps" :key="`${item.index}-${i}`" class="step-row">
      <div class="step-num">{{ i + 1 }}</div>
      <div class="step-main" role="button" tabindex="0" :aria-label="t('stepEditor.edit_step', { name: item.name })" @click="editStep(item)" @keyup.enter="editStep(item)">
        <div class="d-flex align-baseline">
          <span class="font-weight-medium text-truncate mr-auto">{{ item.name }}</span>
          <span class="tabular font-weight-bold ml-2">{{ item.temperature }} {{ appStore.tempUnit }}</span>
        </div>
        <div class="text-caption text-medium-emphasis tabular">
          <template v-if="item.stepTime > 0">{{ t("stepEditor.ramp_min", { n: item.stepTime }) }} · </template>{{ t("stepEditor.hold_min", { n: item.time }) }}
          <template v-if="item.extendStepTimeIfNeeded"> · {{ t("stepEditor.extend_short") }}</template>
          <template v-if="item.allowBoost"> · {{ t("stepEditor.boost_short") }}</template>
        </div>
        <div v-if="item.waitForConfirm || item.confirmAtEnd || (item.pump && item.pump !== 'keep')" class="text-caption tabular">
          <template v-if="item.waitForConfirm">
            {{ item.strikeTemp > 0 ? t("stepEditor.wait_short_strike", { temp: item.strikeTemp, unit: appStore.tempUnit }) : t("stepEditor.wait_short") }}
          </template>
          <template v-if="item.confirmAtEnd"><template v-if="item.waitForConfirm"> · </template>{{ t("stepEditor.confirm_end_short") }}</template>
          <template v-if="item.pump && item.pump !== 'keep'"><template v-if="item.waitForConfirm || item.confirmAtEnd"> · </template>{{ t("stepEditor.pump_short", { mode: pumpLabel(item.pump) }) }}</template>
        </div>
        <div v-if="holdRunsWhileHeating(item)" class="text-caption text-warning d-flex align-center">
          <v-icon :icon="mdiAlertOutline" size="14" class="mr-1" />{{ t("stepEditor.warn_hold_while_heating_short") }}
        </div>
      </div>
      <div class="step-move">
        <v-btn variant="text" :icon="mdiChevronUp" :disabled="i === 0" :aria-label="t('stepEditor.move_up_named', { name: item.name })" @click="moveStep(i, -1)" />
        <v-btn variant="text" :icon="mdiChevronDown" :disabled="i === sortedSteps.length - 1" :aria-label="t('stepEditor.move_down_named', { name: item.name })" @click="moveStep(i, 1)" />
      </div>
    </div>

    <v-dialog v-model="showStepDialog" max-width="560px" persistent scrollable>
      <v-card>
        <v-card-title class="pt-4">{{ originalStep == null ? t('stepEditor.new_step') : t('general.edit') }}</v-card-title>

        <v-card-text>
          <v-form :key="formKey" ref="stepForm" @submit.prevent>
            <v-text-field v-model="editingStep.name" :label='t("stepEditor.name")' :rules="[nameRule]" maxlength="40" class="mb-2" />
            <v-row dense>
              <v-col cols="12" sm="6">
                <NumberField v-model="fTemperature" :min="0" min-exclusive :max="maxTemp" :decimals="1" :label="`${t('stepEditor.temperature')} (${appStore.tempUnit})`" />
              </v-col>
              <v-col cols="12" sm="6">
                <NumberField v-model="fIndex" :min="0" :max="MAX_INDEX" integer :label='t("stepEditor.index")' :error-messages="indexError" :hint="t('stepEditor.index_hint')" persistent-hint />
              </v-col>
              <v-col cols="12" sm="6">
                <NumberField v-model="fStepTime" :min="0" :max="MAX_MINUTES" integer suffix="min" :label='t("stepEditor.step_time")' :hint="t('stepEditor.step_time_hint')" persistent-hint />
              </v-col>
              <v-col cols="12" sm="6">
                <NumberField v-model="fTime" :min="0" :max="MAX_MINUTES" integer suffix="min" :label='t("stepEditor.hold_time")' :hint="t('stepEditor.hold_time_hint')" persistent-hint />
              </v-col>
            </v-row>

            <v-checkbox v-model="editingStep.extendStepTimeIfNeeded" :label='t("stepEditor.extend_step_time")' :hint="t('stepEditor.extend_hint')" persistent-hint class="mt-2" />
            <v-alert v-if="dialogWarning" type="warning" density="compact" variant="tonal" class="mb-2">{{ t("stepEditor.warn_hold_while_heating") }}</v-alert>

            <v-checkbox v-model="editingStep.allowBoost" :label='t("stepEditor.allow_boost")' :hint="t('stepEditor.boost_hint')" persistent-hint />

            <v-checkbox v-model="editingStep.waitForConfirm" :label='t("stepEditor.wait_for_confirm")' :hint="t('stepEditor.wait_for_confirm_hint')" persistent-hint />
            <NumberField v-if="editingStep.waitForConfirm" v-model="fStrike" optional :min="0" :max="maxTemp" :decimals="1" class="ml-10 mb-2"
              :label="`${t('stepEditor.strike_temp')} (${appStore.tempUnit})`" :hint="t('stepEditor.strike_temp_hint')" persistent-hint :error-messages="strikeError" />

            <v-checkbox v-model="editingStep.confirmAtEnd" :label='t("stepEditor.confirm_at_end")' :hint="t('stepEditor.confirm_at_end_hint')" persistent-hint />

            <v-select v-model="editingStep.pump" :items="pumpItems" :label="t('stepEditor.pump')" :hint="t('stepEditor.pump_hint')" persistent-hint class="mt-4" />
          </v-form>
        </v-card-text>

        <v-card-actions class="flex-wrap">
          <v-btn v-if="originalStep != null" color="error" variant="text" min-height="44" :prepend-icon="mdiDelete" @click="openStepsDeleteDialog">{{ t("stepEditor.delete_step") }}</v-btn>
          <v-spacer />
          <v-btn variant="text" min-height="44" @click="closeDialog">
            {{ t('general.cancel') }}
          </v-btn>
          <v-btn color="primary" variant="flat" min-height="44" @click="saveStep">
            {{ t('general.apply') }}
          </v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-dialog v-model="showStepDeleteDialog" max-width="420px">
      <v-card>
        <v-card-title class="pt-4">{{ t('general.delete_message') }}</v-card-title>
        <v-card-text v-if="deletingStep != null">
          {{ deletingStep.name }}
          <div class="text-caption text-medium-emphasis mt-2">{{ t("stepEditor.delete_hint") }}</div>
        </v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" min-height="44" @click="closeDeleteDialog">{{ t('general.cancel') }}</v-btn>
          <v-btn color="error" variant="flat" min-height="44" @click="stepDeleteItemOk">{{ t('general.delete') }}</v-btn>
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
  min-height: 44px;
  cursor: pointer;
}
/* Verschiebe-Knöpfe nebeneinander, je 48 px (Touch-Ziel ≥ 44 px) */
.step-move {
  display: flex;
  flex: none;
}
.step-main .d-flex .tabular {
  white-space: nowrap;
}
.empty {
  padding: 16px;
  border: 1px dashed rgba(var(--v-border-color), 0.2);
  border-radius: 12px;
  text-align: center;
}
</style>
