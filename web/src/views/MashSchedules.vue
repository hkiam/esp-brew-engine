<script lang="ts" setup>
/*
 * Maisch-/Kochpläne: Übersicht als Karten, Bearbeiten in einem Editor mit Speicherleiste.
 * Änderungen bleiben lokal, bis "Speichern" gedrückt wird; ungespeicherte Änderungen werden beim
 * Verlassen abgefragt (Zurück, Routenwechsel, Neuladen/Schließen des Tabs). Ein geänderter Name legt
 * einen neuen Plan an (die Firmware speichert nach Namen).
 * Entwürfe werden zusätzlich verzögert im localStorage gesichert und beim nächsten Öffnen angeboten.
 */
import NotificationEditor from "@/components/NotificationEditor.vue";
import StepEditor from "@/components/StepEditor.vue";
import { apiErrorText } from "@/helpers/apiErrors";
import { compactSchedule, findOrphanNotification, remapNotifications } from "@/helpers/notificationText";
import WebConn from "@/helpers/webConn";
import type { IMashSchedule } from "@/interfaces/IMashSchedule";
import { type IMashStep, normalizeMashStep } from "@/interfaces/IMashStep";
import { type INotification, normalizeNotification } from "@/interfaces/INotification";
import { useAppStore } from "@/store/app";
import { useLiveStore } from "@/store/live";
import { mdiArrowLeft, mdiChevronRight, mdiContentCopy, mdiDelete, mdiFire, mdiPlus } from "@mdi/js";
import { computed, inject, onBeforeUnmount, onMounted, ref, watch } from "vue";
import { useI18n } from "vue-i18n";
import { onBeforeRouteLeave } from "vue-router";

const { t, te, locale } = useI18n({ useScope: "global" });
const webConn = inject<WebConn>("webConn");
const appStore = useAppStore();
const live = useLiveStore();

// Grenzen der Firmware (validateSchedule)
const MAX_STEPS = 30;
const MAX_NOTIFICATIONS = 50;

const deepClone = <T>(value: T): T => JSON.parse(JSON.stringify(value));
const normalizeSteps = (list: Array<Partial<IMashStep>> | null | undefined): Array<IMashStep> => (Array.isArray(list) ? list.map((s) => normalizeMashStep(deepClone(s))) : []);
const normalizeNotifications = (list: Array<Partial<INotification>> | null | undefined): Array<INotification> => (Array.isArray(list) ? list.map((n) => normalizeNotification(deepClone(n))) : []);

// ------------------------------------------------------------------ Übersicht
const schedules = computed(() => [...appStore.mashSchedules].sort((a, b) => a.name.localeCompare(b.name)));
const minutes = (s: IMashSchedule) => s.steps.reduce((sum, st) => sum + (st.stepTime || 0) + (st.time || 0), 0);
const formatMinutes = (m: number) => {
  const h = Math.floor(m / 60);
  const min = Math.round(m % 60);
  return h > 0 ? `${h} h ${String(min).padStart(2, "0")} min` : `${min} min`;
};

// kleines Temperaturprofil als SVG-Pfad (Breite 120, Höhe 32)
const profilePath = (s: IMashSchedule) => {
  const steps = [...s.steps].sort((a, b) => a.index - b.index);
  const total = Math.max(1, minutes(s));
  const temps = steps.map((st) => st.temperature);
  const lo = Math.min(...temps, 40) - 5;
  const hi = Math.max(...temps, 80) + 5;
  const y = (v: number) => 30 - ((v - lo) / (hi - lo)) * 28;
  let x = 0;
  let d = `M0 ${y(steps[0]?.temperature ?? lo).toFixed(1)}`;
  steps.forEach((st) => {
    x += ((st.stepTime || 0) / total) * 120;
    d += ` L${x.toFixed(1)} ${y(st.temperature).toFixed(1)}`;
    x += ((st.time || 0) / total) * 120;
    d += ` L${x.toFixed(1)} ${y(st.temperature).toFixed(1)}`;
  });
  return d;
};

// ------------------------------------------------------------------ Editor
const editing = ref(false);
const originalName = ref<string | null>(null); // null = neuer Plan
const name = ref("");
const boil = ref(false);
const nextSchedule = ref<string | null>(null);
const steps = ref<Array<IMashStep>>([]);
const notifications = ref<Array<INotification>>([]);
let snapshot = "";

const current = () => JSON.stringify({ n: name.value.trim(), b: boil.value, x: nextSchedule.value ?? "", s: steps.value, no: notifications.value });
const dirty = computed(() => editing.value && current() !== snapshot);

// Hinweise wandern mit, wenn sich Rasten-Indizes ändern (Verschieben, Indexfeld)
const onReindex = (map: Record<number, number>) => {
  notifications.value = remapNotifications(notifications.value, map);
};

// "Danach anbieten": ein anderer Plan; ein nicht (mehr) vorhandener bleibt sichtbar und wird markiert
const nextScheduleMissing = computed(() => nextSchedule.value != null && nextSchedule.value !== "" && !appStore.mashSchedules.some((s) => s.name === nextSchedule.value));
const nextScheduleItems = computed(() => {
  const own = name.value.trim();
  const items = schedules.value.filter((s) => s.name !== own && s.name !== originalName.value).map((s) => ({ title: s.name, value: s.name }));
  if (nextScheduleMissing.value && nextSchedule.value != null) {
    items.push({ title: t("mashSchedules.next_schedule_missing_item", { name: nextSchedule.value }), value: nextSchedule.value });
  }
  return items;
});
const nextScheduleIsSelf = computed(() => nextSchedule.value != null && nextSchedule.value !== "" && nextSchedule.value === name.value.trim());

// ------------------------------------------------------------------ Entwürfe (localStorage)
interface IScheduleDraft {
  savedAt: number;
  name: string;
  boil: boolean;
  nextSchedule: string | null;
  steps: Array<IMashStep>;
  notifications: Array<INotification>;
}
const DRAFT_PREFIX = "scheduleDraft:";
// eigener Schlüssel für neue (noch nicht gespeicherte) Pläne und Kopien
const DRAFT_NEW_KEY = "scheduleDraftNew";
const DRAFT_DELAY_MS = 800;
const draftKeyFor = (planName: string | null) => (planName == null ? DRAFT_NEW_KEY : `${DRAFT_PREFIX}${planName}`);

let draftKey = DRAFT_NEW_KEY;
let draftTimer: ReturnType<typeof setTimeout> | null = null;
// solange die Wiederherstellen-Frage offen ist, den gespeicherten Entwurf nicht überschreiben
const draftPending = ref(false);
const draftDialog = ref(false);
const draftFound = ref<IScheduleDraft | null>(null);

const readDraft = (key: string): IScheduleDraft | null => {
  try {
    const rawText = window.localStorage.getItem(key);
    if (rawText == null) {
      return null;
    }
    const d = JSON.parse(rawText);
    if (d == null || typeof d !== "object" || !Array.isArray(d.steps) || !Array.isArray(d.notifications) || typeof d.savedAt !== "number") {
      return null;
    }
    return {
      savedAt: d.savedAt,
      name: typeof d.name === "string" ? d.name : "",
      boil: d.boil === true,
      nextSchedule: typeof d.nextSchedule === "string" && d.nextSchedule !== "" ? d.nextSchedule : null,
      steps: normalizeSteps(d.steps),
      notifications: normalizeNotifications(d.notifications),
    };
  } catch {
    return null;
  }
};

const writeDraft = () => {
  try {
    const d: IScheduleDraft = { savedAt: Date.now(), name: name.value, boil: boil.value, nextSchedule: nextSchedule.value, steps: steps.value, notifications: notifications.value };
    window.localStorage.setItem(draftKey, JSON.stringify(d));
  } catch {
    // Speicher voll oder gesperrt (privater Modus): Entwurf ist nur eine Zusatzsicherung
  }
};

const removeDraft = (key: string) => {
  try {
    window.localStorage.removeItem(key);
  } catch {
    // nicht kritisch
  }
};

const cancelDraftTimer = () => {
  if (draftTimer != null) {
    clearTimeout(draftTimer);
    draftTimer = null;
  }
};

// Stand sichern bzw. Entwurf entfernen, sobald nichts mehr ungespeichert ist
const syncDraft = () => {
  cancelDraftTimer();
  if (!editing.value || draftPending.value) {
    return;
  }
  if (dirty.value) {
    writeDraft();
  } else {
    removeDraft(draftKey);
  }
};

watch(
  () => (editing.value ? current() : null),
  () => {
    if (!editing.value || draftPending.value) {
      return;
    }
    cancelDraftTimer();
    draftTimer = setTimeout(syncDraft, DRAFT_DELAY_MS);
  },
);

const draftDate = computed(() => {
  if (draftFound.value == null) {
    return "";
  }
  try {
    return new Date(draftFound.value.savedAt).toLocaleString(locale.value);
  } catch {
    return new Date(draftFound.value.savedAt).toLocaleString();
  }
});

const restoreDraft = () => {
  const d = draftFound.value;
  if (d != null) {
    name.value = d.name;
    boil.value = d.boil;
    nextSchedule.value = d.nextSchedule;
    steps.value = d.steps;
    notifications.value = d.notifications;
  }
  draftFound.value = null;
  draftDialog.value = false;
  draftPending.value = false;
  syncDraft();
};

const discardDraft = () => {
  removeDraft(draftKey);
  draftFound.value = null;
  draftDialog.value = false;
  draftPending.value = false;
};

const offerDraft = () => {
  const d = readDraft(draftKey);
  if (d == null) {
    return;
  }
  const same = JSON.stringify({ n: d.name.trim(), b: d.boil, x: d.nextSchedule ?? "", s: d.steps, no: d.notifications }) === current();
  if (same) {
    removeDraft(draftKey);
    return;
  }
  draftFound.value = d;
  draftPending.value = true;
  draftDialog.value = true;
};

// ------------------------------------------------------------------ Öffnen
const openEditor = (s: IMashSchedule | null, copy = false) => {
  cancelDraftTimer();
  originalName.value = s && !copy ? s.name : null;
  name.value = s ? (copy ? `${s.name} (${t("mashSchedules.copy_suffix")})` : s.name) : "";
  boil.value = s?.boil ?? false;
  nextSchedule.value = s?.nextSchedule ? s.nextSchedule : null;
  steps.value = normalizeSteps(s?.steps);
  notifications.value = normalizeNotifications(s?.notifications);
  snapshot = copy ? "" : current();
  draftKey = draftKeyFor(originalName.value);
  draftPending.value = false;
  editing.value = true;
  window.scrollTo({ top: 0 });
  // eine Kopie ist selbst neu: keinen alten Entwurf darüberlegen
  if (!copy) {
    offerDraft();
  }
};

const isRunningPlan = computed(() => live.running && originalName.value != null && live.runningSchedule === originalName.value);
const renamed = computed(() => originalName.value != null && name.value.trim() !== originalName.value);

// ------------------------------------------------------------------ Rückmeldungen
const saving = ref(false);
const snackbar = ref(false);
const snackbarText = ref("");
const snackbarColor = ref("success");
const notify = (ok: boolean, text: string) => {
  snackbarColor.value = ok ? "success" : "error";
  snackbarText.value = text;
  snackbar.value = true;
};

const save = async () => {
  if (saving.value) {
    return;
  }
  const n = name.value.trim();
  if (n === "") {
    notify(false, t("mashSchedules.name_required"));
    return;
  }
  if (steps.value.length === 0) {
    notify(false, t("mashSchedules.no_steps"));
    return;
  }
  if (steps.value.length > MAX_STEPS || notifications.value.length > MAX_NOTIFICATIONS) {
    notify(false, t("mashSchedules.too_many_entries", { steps: MAX_STEPS, notifications: MAX_NOTIFICATIONS }));
    return;
  }
  if (new Set(steps.value.map((s) => s.index)).size !== steps.value.length) {
    notify(false, t("mashSchedules.duplicate_index"));
    return;
  }
  // ein Hinweis auf eine nicht vorhandene Rast würde nie ausgelöst
  const orphan = findOrphanNotification(steps.value, notifications.value);
  if (orphan != null) {
    notify(false, t("mashSchedules.notification_missing_step", { name: orphan.name }));
    return;
  }
  if (nextScheduleIsSelf.value) {
    notify(false, t("mashSchedules.next_schedule_self"));
    return;
  }
  const isNew = !appStore.mashSchedules.some((s) => s.name === n);
  if (isNew && appStore.mashSchedules.length >= appStore.maxSchedules) {
    notify(false, t("mashSchedules.max_schedules_reached", [appStore.maxSchedules]));
    return;
  }
  const plan = compactSchedule(steps.value, notifications.value);
  const data: IMashSchedule = { name: n, boil: boil.value, temporary: false, nextSchedule: nextSchedule.value ?? "", steps: plan.steps, notifications: plan.notifications };

  saving.value = true;
  try {
    const r = await webConn!.doPostRequest({ command: "SaveMashSchedule", data });
    if (!r.success) {
      notify(false, apiErrorText(t, te, r, "general.save_failed"));
      return;
    }
    cancelDraftTimer();
    removeDraft(draftKey);
    removeDraft(draftKeyFor(n));
    steps.value = plan.steps;
    notifications.value = plan.notifications;
    name.value = n;
    originalName.value = n;
    draftKey = draftKeyFor(n);
    snapshot = current();
    await appStore.getMashSchedules();
    notify(true, isRunningPlan.value ? t("mashSchedules.saved_running") : t("general.saved"));
  } finally {
    saving.value = false;
  }
};

// Verwerfen / Zurück mit Rückfrage bei ungespeicherten Änderungen
const leaveDialog = ref(false);
const leaveText = ref("");
let pendingLeave: (() => void) | null = null;
const closeEditor = () => {
  cancelDraftTimer();
  editing.value = false;
  draftPending.value = false;
  draftDialog.value = false;
  draftFound.value = null;
  snapshot = "";
};
// bewusst verworfen: Entwurf gehört nicht mehr angeboten
const discardAndClose = () => {
  removeDraft(draftKey);
  closeEditor();
};
const requestClose = () => {
  if (!dirty.value) {
    closeEditor();
    return;
  }
  pendingLeave = discardAndClose;
  leaveText.value = t("mashSchedules.leave_text");
  leaveDialog.value = true;
};
const confirmLeave = () => {
  leaveDialog.value = false;
  const f = pendingLeave;
  pendingLeave = null;
  f?.();
};
const cancelLeave = () => {
  leaveDialog.value = false;
  pendingLeave = null;
};

onBeforeRouteLeave((_to, _from, next) => {
  if (!dirty.value) {
    closeEditor();
    next();
    return;
  }
  pendingLeave = () => {
    discardAndClose();
    next();
  };
  leaveText.value = t("general.unsaved_changes");
  leaveDialog.value = true;
  next(false);
});

// Neuladen/Schließen des Tabs: Entwurf sofort sichern und Browser-Rückfrage auslösen
const onBeforeUnload = (e: BeforeUnloadEvent) => {
  if (!dirty.value) {
    return;
  }
  if (!draftPending.value) {
    cancelDraftTimer();
    writeDraft();
  }
  e.preventDefault();
  // ältere Browser brauchen returnValue
  e.returnValue = "";
};

// Löschen
const deleteDialog = ref(false);
const remove = async () => {
  deleteDialog.value = false;
  if (originalName.value == null || saving.value) {
    return;
  }
  saving.value = true;
  try {
    const r = await webConn!.doPostRequest({ command: "DeleteMashSchedule", data: { name: originalName.value } });
    if (!r.success) {
      notify(false, apiErrorText(t, te, r, "mashSchedules.delete_failed"));
      return;
    }
    removeDraft(draftKey);
    await appStore.getMashSchedules();
    notify(true, t("mashSchedules.deleted"));
    closeEditor();
  } finally {
    saving.value = false;
  }
};

const duplicate = () => {
  openEditor({ name: originalName.value ?? name.value, boil: boil.value, temporary: false, nextSchedule: nextSchedule.value, steps: steps.value, notifications: notifications.value }, true);
};

onMounted(() => {
  window.addEventListener("beforeunload", onBeforeUnload);
  appStore.getMashSchedules();
});

onBeforeUnmount(() => {
  window.removeEventListener("beforeunload", onBeforeUnload);
  // letzten Stand noch sichern, falls die Seite ohne Rückfrage verlassen wird
  if (draftTimer != null) {
    syncDraft();
  }
});
</script>

<template>
  <div>
    <!-- ============================================================ Übersicht -->
    <template v-if="!editing">
      <div class="d-flex align-center mb-4 flex-wrap ga-2">
        <div class="text-body-2 text-medium-emphasis mr-auto">
          {{ t("mashSchedules.count", { n: schedules.length, max: appStore.maxSchedules }) }}
        </div>
        <v-btn color="primary" variant="flat" :prepend-icon="mdiPlus" :disabled="schedules.length >= appStore.maxSchedules" @click="openEditor(null)">
          {{ t("mashSchedules.new") }}
        </v-btn>
      </div>

      <v-row dense>
        <v-col v-for="s in schedules" :key="s.name" cols="12" sm="6" lg="4">
          <v-card class="pa-4 plan-card" @click="openEditor(s)">
            <div class="d-flex align-start">
              <div class="min-w-0 mr-auto">
                <div class="text-subtitle-1 font-weight-bold text-truncate">{{ s.name }}</div>
                <div class="text-body-2 text-medium-emphasis">
                  {{ t("control.steps_count", { n: s.steps.length }, s.steps.length) }} · {{ formatMinutes(minutes(s)) }}
                  <template v-if="s.notifications.length"> · {{ t("mashSchedules.notifications_count", { n: s.notifications.length }, s.notifications.length) }}</template>
                </div>
                <div v-if="s.nextSchedule" class="text-caption text-medium-emphasis text-truncate">{{ t("mashSchedules.next_schedule_card", { name: s.nextSchedule }) }}</div>
              </div>
              <v-icon :icon="mdiChevronRight" class="text-medium-emphasis" />
            </div>
            <div class="d-flex align-end mt-3">
              <svg viewBox="0 0 120 32" class="profile" preserveAspectRatio="none" aria-hidden="true"><path :d="profilePath(s)" /></svg>
              <v-spacer />
              <v-chip v-if="live.running && live.runningSchedule === s.name" size="small" color="success" variant="tonal" class="ml-2">
                <span class="dot pulse mr-1" />{{ t("control.status_running") }}
              </v-chip>
              <v-chip v-if="s.boil" size="small" color="heat" variant="tonal" :prepend-icon="mdiFire" class="ml-2">{{ t("mashSchedules.is_boil") }}</v-chip>
            </div>
          </v-card>
        </v-col>
      </v-row>

      <div v-if="schedules.length === 0" class="empty text-medium-emphasis">{{ t("mashSchedules.empty") }}</div>
    </template>

    <!-- ============================================================ Editor -->
    <template v-else>
      <div class="d-flex align-center mb-4 ga-2">
        <v-btn :icon="mdiArrowLeft" variant="text" :aria-label="t('general.back')" @click="requestClose" />
        <div class="text-h6 font-weight-bold text-truncate mr-auto">{{ originalName ?? t("mashSchedules.new") }}</div>
        <v-chip v-if="dirty" size="small" color="warning" variant="tonal">{{ t("mashSchedules.unsaved") }}</v-chip>
      </div>

      <v-alert v-if="isRunningPlan" type="info" class="mb-4">{{ t("mashSchedules.running_hint") }}</v-alert>

      <v-card class="pa-4 mb-4">
        <v-row dense>
          <v-col cols="12" sm="8">
            <v-text-field v-model="name" :label="t('mashSchedules.name')" maxlength="40" :hint="renamed ? t('mashSchedules.rename_hint') : ''" persistent-hint />
          </v-col>
          <v-col cols="12" sm="4" class="d-flex align-center">
            <v-switch v-model="boil" :label="t('mashSchedules.is_boil')" color="heat" hide-details />
          </v-col>
          <v-col cols="12">
            <v-select v-model="nextSchedule" :items="nextScheduleItems" :label="t('mashSchedules.next_schedule')" clearable
              :placeholder="t('mashSchedules.next_schedule_none')" persistent-placeholder :hint="t('mashSchedules.next_schedule_hint')" persistent-hint
              :no-data-text="t('mashSchedules.next_schedule_no_data')"
              :error-messages="nextScheduleIsSelf ? t('mashSchedules.next_schedule_self') : nextScheduleMissing ? t('mashSchedules.next_schedule_missing') : ''"
              @click:clear="nextSchedule = null" />
          </v-col>
        </v-row>
      </v-card>

      <v-card class="pa-4 mb-4">
        <StepEditor v-model="steps" :allow-new="true" :label="t('mashSchedules.steps')" @reindex="onReindex" />
      </v-card>

      <v-card class="pa-4 mb-4">
        <v-alert v-if="notifications.length > MAX_NOTIFICATIONS" type="warning" density="compact" class="mb-2">
          {{ t("mashSchedules.too_many_notifications", { max: MAX_NOTIFICATIONS }) }}
        </v-alert>
        <NotificationEditor v-model="notifications" :allow-new="true" :steps="steps" :boil="boil" :label="t('mashSchedules.notifications')" />
      </v-card>

      <div v-if="originalName" class="d-flex flex-wrap ga-2 mb-16">
        <v-btn variant="tonal" min-height="44" :prepend-icon="mdiContentCopy" :disabled="saving" @click="duplicate">
          {{ t("mashSchedules.duplicate") }}
        </v-btn>
        <v-btn variant="tonal" color="error" min-height="44" :prepend-icon="mdiDelete" :disabled="saving || isRunningPlan" @click="deleteDialog = true">{{ t("general.delete") }}</v-btn>
      </div>

      <!-- Speicherleiste -->
      <div class="save-bar">
        <v-btn variant="text" size="large" @click="requestClose">{{ dirty ? t("mashSchedules.discard") : t("general.close") }}</v-btn>
        <v-btn color="primary" variant="flat" size="large" :loading="saving" :disabled="saving || (!dirty && originalName != null)" @click="save">{{ t("general.save") }}</v-btn>
      </div>
    </template>

    <!-- ============================================================ Dialoge -->
    <v-dialog v-model="leaveDialog" max-width="420">
      <v-card>
        <v-card-title class="pt-4">{{ t("mashSchedules.leave_title") }}</v-card-title>
        <v-card-text>{{ leaveText }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" min-height="44" @click="cancelLeave">{{ t("mashSchedules.keep_editing") }}</v-btn>
          <v-btn color="warning" variant="flat" min-height="44" @click="confirmLeave">{{ t("mashSchedules.discard") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-dialog v-model="draftDialog" max-width="460" persistent>
      <v-card>
        <v-card-title class="pt-4">{{ t("mashSchedules.draft_title") }}</v-card-title>
        <v-card-text>{{ t("mashSchedules.draft_text", { date: draftDate }) }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" min-height="44" @click="discardDraft">{{ t("mashSchedules.draft_discard") }}</v-btn>
          <v-btn color="primary" variant="flat" min-height="44" @click="restoreDraft">{{ t("mashSchedules.draft_restore") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-dialog v-model="deleteDialog" max-width="420">
      <v-card>
        <v-card-title class="pt-4">{{ t("mashSchedules.delete_title") }}</v-card-title>
        <v-card-text>{{ t("mashSchedules.delete_text", { name: originalName ?? "" }) }}</v-card-text>
        <v-card-actions>
          <v-spacer />
          <v-btn variant="text" @click="deleteDialog = false">{{ t("general.cancel") }}</v-btn>
          <v-btn color="error" variant="flat" @click="remove">{{ t("general.delete") }}</v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-snackbar v-model="snackbar" :color="snackbarColor" :timeout="snackbarColor === 'error' ? 8000 : 3000">
      {{ snackbarText }}
      <template v-slot:actions>
        <v-btn variant="text" @click="snackbar = false">{{ t("general.close") }}</v-btn>
      </template>
    </v-snackbar>
  </div>
</template>

<style scoped>
.plan-card {
  cursor: pointer;
  transition: border-color 0.15s;
}
.plan-card:hover {
  border-color: rgba(var(--v-theme-primary), 0.5) !important;
}
.profile {
  width: 120px;
  height: 32px;
}
.profile path {
  fill: none;
  stroke: rgb(var(--v-theme-target));
  stroke-width: 2;
  stroke-linejoin: round;
  vector-effect: non-scaling-stroke;
}
.min-w-0 {
  min-width: 0;
}
.empty {
  padding: 32px;
  text-align: center;
  border: 1px dashed rgba(var(--v-border-color), 0.2);
  border-radius: 16px;
}
.save-bar {
  position: sticky;
  bottom: 0;
  display: flex;
  justify-content: flex-end;
  gap: 8px;
  padding: 12px 0;
  margin-top: 8px;
  background: linear-gradient(to top, rgb(var(--v-theme-background)) 70%, transparent);
  z-index: 2;
}
</style>
