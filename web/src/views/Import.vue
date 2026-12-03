<script lang="ts" setup>
/*
 * Rezeptimport (BeerXML, Brewfather-JSON) in einen Maisch- und einen Kochplan.
 * Die Umwandlung steckt in helpers/recipeImport.ts; hier nur Datei lesen, Auswahl, Anzeige und Senden.
 * Was nicht übernommen oder angepasst wurde, steht vor dem Übernehmen in einer eigenen Liste.
 */
import NotificationEditor from "@/components/NotificationEditor.vue";
import StepEditor from "@/components/StepEditor.vue";
import TemperatureScale from "@/enums/TemperatureScale";
import { apiErrorText } from "@/helpers/apiErrors";
import { compactSchedule, findOrphanNotification, remapNotifications } from "@/helpers/notificationText";
import { type IRawRecipe, ImportError, brewfatherRecipeName, childText, convertRecipe, listBrewfatherRecipes, readBeerXmlRecipe, readBrewfatherRecipe } from "@/helpers/recipeImport";
import WebConn from "@/helpers/webConn";
import type { IImportedBeer } from "@/interfaces/IImportedBeer";
import type { IMashSchedule } from "@/interfaces/IMashSchedule";
import type { ITitleValue } from "@/interfaces/ITitleValue";
import { useAppStore } from "@/store/app";
import { computed, inject, onBeforeUnmount, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";

const { t, te } = useI18n({ useScope: "global" });

const webConn = inject<WebConn>("webConn");
const appStore = useAppStore();

// Grenzen der Firmware (validateSchedule)
const MAX_STEPS = 30;
const MAX_NOTIFICATIONS = 50;

const chosenFiles = ref<Array<File>>([]);

// gefundene Rezepte der Datei (BeerXML-Elemente oder Brewfather-Objekte), Auswahl bei mehreren
const recipeReaders = ref<Array<() => IRawRecipe>>([]);
const foundRecipies = ref<Array<ITitleValue>>();
const showSelection = ref(false);

const temporary = ref(true);
const uploading = ref(false);
// importiert, aber noch nicht an das Gerät übertragen
const uploaded = ref(true);

// Rückmeldung (grün = ok, rot = Fehler, orange = Hinweis)
const snackbar = ref<boolean>(false);
const snackbarText = ref<string>("");
const snackbarColor = ref<string>("success");

const showMessage = (color: "success" | "error" | "warning" | "info", text: string) => {
  snackbarColor.value = color;
  snackbarText.value = text;
  snackbar.value = true;
};

const emptyBeer = (): IImportedBeer => ({
  name: "",
  mashSteps: [],
  mashNotifications: [],
  mashNotificationsGrouped: [],
  boilSteps: [],
  boilNotifications: [],
  boilNotificationsGrouped: [],
  notes: [],
});

const importedBeer = ref<IImportedBeer>(emptyBeer());
const hasBeer = computed(() => importedBeer.value.name != null && importedBeer.value.name !== "");
const hasUnsavedImport = computed(() => hasBeer.value && !uploaded.value);
const skippedNotes = computed(() => importedBeer.value.notes.filter((n) => n.kind === "skipped"));
const adjustedNotes = computed(() => importedBeer.value.notes.filter((n) => n.kind === "adjusted"));

const mashName = computed(() => `${importedBeer.value.name} (Mash)`);
const boilName = computed(() => `${importedBeer.value.name} (Boil)`);
const planCount = computed(() => (importedBeer.value.mashSteps.length > 0 ? 1 : 0) + (importedBeer.value.boilSteps.length > 0 ? 1 : 0));

const tr = (key: string, named?: Record<string, unknown>) => (named ? t(key, named) : t(key));

// Einlesen absichern: unerwartetes Format -> verständliche Meldung statt Absturz
const tryParseBeer = (read: () => IRawRecipe) => {
  try {
    const beer = convertRecipe(read(), { t: tr, fahrenheit: appStore.temperatureScale === TemperatureScale.Fahrenheit });
    importedBeer.value = beer;
    uploaded.value = false;
    if (beer.mashSteps.length > MAX_STEPS || beer.mashNotificationsGrouped.length > MAX_NOTIFICATIONS || beer.boilNotificationsGrouped.length > MAX_NOTIFICATIONS) {
      showMessage("warning", t("import.too_many_entries", { steps: MAX_STEPS, notifications: MAX_NOTIFICATIONS }));
    } else if (beer.notes.length > 0) {
      showMessage("info", t("import.check_notes", { n: beer.notes.length }));
    }
  } catch (error: any) {
    importedBeer.value = emptyBeer();
    uploaded.value = true;
    if (error instanceof ImportError) {
      showMessage("error", error.message);
    } else {
      console.error(error);
      showMessage("error", t("import.parse_error", { error: String(error?.message ?? error) }));
    }
  }
};

const offerRecipes = (titles: Array<string | null>, readers: Array<() => IRawRecipe>) => {
  recipeReaders.value = readers;
  if (readers.length === 1) {
    tryParseBeer(readers[0]);
    return;
  }
  foundRecipies.value = titles.map((title, i) => ({ title: title || t("import.unnamed"), value: i }));
  // Show dialog to select a beer
  showSelection.value = true;
};

const parseXml = (text: string) => {
  const doc = new DOMParser().parseFromString(text, "text/xml");
  if (doc.getElementsByTagName("parsererror").length > 0) {
    showMessage("error", t("import.invalid_xml"));
    return;
  }
  const recipes = Array.from(doc.getElementsByTagName("RECIPE"));
  if (recipes.length === 0) {
    showMessage("warning", t("import.no_recipes"));
    return;
  }
  offerRecipes(
    recipes.map((r) => childText(r, "NAME")),
    recipes.map((r) => () => readBeerXmlRecipe(r)),
  );
};

const parseJson = (text: string) => {
  let data: unknown;
  try {
    data = JSON.parse(text);
  } catch {
    showMessage("error", t("import.invalid_json"));
    return;
  }
  const recipes = listBrewfatherRecipes(data);
  if (recipes.length === 0) {
    showMessage("warning", t("import.no_recipes_json"));
    return;
  }
  offerRecipes(
    recipes.map((r) => brewfatherRecipeName(r)),
    recipes.map((r) => () => readBrewfatherRecipe(r)),
  );
};

const parseFile = (text: string) => {
  try {
    const trimmed = text.replace(/^\uFEFF/, "").trimStart();
    if (trimmed.startsWith("{") || trimmed.startsWith("[")) {
      parseJson(trimmed);
    } else {
      parseXml(text);
    }
  } catch (error: any) {
    console.error(error);
    showMessage("error", t("import.parse_error", { error: String(error?.message ?? error) }));
  }
};

const selectBeer = (args: any) => {
  showSelection.value = false;
  const read = recipeReaders.value[Number(args?.id)];
  if (read != null) {
    tryParseBeer(read);
  }
};

const fileSelected = () => {
  if (chosenFiles.value == null || chosenFiles.value.length === 0) {
    showMessage("warning", t("import.no_file_choosen"));
    return;
  }

  const file: Blob = chosenFiles.value[0];
  const reader = new FileReader();
  reader.onload = () => {
    parseFile(String(reader.result ?? ""));
  };
  reader.onerror = () => {
    showMessage("error", t("import.read_error"));
  };
  reader.readAsText(file);
};

// Hinweise wandern mit, wenn Rasten verschoben werden
const onMashReindex = (map: Record<number, number>) => {
  importedBeer.value.mashNotificationsGrouped = remapNotifications(importedBeer.value.mashNotificationsGrouped, map);
};
const onBoilReindex = (map: Record<number, number>) => {
  importedBeer.value.boilNotificationsGrouped = remapNotifications(importedBeer.value.boilNotificationsGrouped, map);
};

const sendSchedule = async (schedule: IMashSchedule) => {
  const requestData = {
    command: temporary.value ? "SetMashSchedule" : "SaveMashSchedule",
    data: schedule,
  };
  return await webConn?.doPostRequest(requestData);
};

const upload = async () => {
  if (uploading.value) {
    return;
  }

  const beer = importedBeer.value;
  if (!hasBeer.value || planCount.value === 0) {
    showMessage("warning", t("import.import_first"));
    return;
  }

  // Hinweise auf nicht (mehr) vorhandene Rasten würden nie ausgelöst
  const orphan = findOrphanNotification(beer.mashSteps, beer.mashNotificationsGrouped) ?? findOrphanNotification(beer.boilSteps, beer.boilNotificationsGrouped);
  if (orphan != null) {
    showMessage("error", t("mashSchedules.notification_missing_step", { name: orphan.name }));
    return;
  }

  const hasMash = beer.mashSteps.length > 0;
  const hasBoil = beer.boilSteps.length > 0;
  const mash = compactSchedule(beer.mashSteps, beer.mashNotificationsGrouped);
  const boil = compactSchedule(beer.boilSteps, beer.boilNotificationsGrouped);

  uploading.value = true;
  try {
    // Kochplan zuerst: der Maischplan verweist mit nextSchedule auf ihn
    if (hasBoil) {
      const result = await sendSchedule({ name: boilName.value, boil: true, temporary: temporary.value, nextSchedule: "", steps: boil.steps, notifications: boil.notifications });
      if (result === undefined || !result.success) {
        showMessage("error", apiErrorText(t, te, result, "import.boil_failed"));
        return;
      }
    }

    if (hasMash) {
      const result = await sendSchedule({
        name: mashName.value,
        boil: false,
        temporary: temporary.value,
        // nach dem Maischen den Kochplan zum Start anbieten
        nextSchedule: hasBoil ? boilName.value : "",
        steps: mash.steps,
        notifications: mash.notifications,
      });
      if (result === undefined || !result.success) {
        showMessage("error", hasBoil ? `${apiErrorText(t, te, result, "import.mash_failed")} (${t("import.boil_already_imported")})` : apiErrorText(t, te, result, "import.mash_failed"));
        return;
      }
    }

    uploaded.value = true;
    showMessage("success", t("import.imported"));
  } finally {
    uploading.value = false;
    appStore.getMashSchedules();
  }
};

const temporaryChanged = () => {
  // we need to check if we have reached our max
  if (!temporary.value) {
    const count = appStore.mashSchedules.filter((s) => s.name !== mashName.value && s.name !== boilName.value).length;
    if (count > appStore.maxSchedules.valueOf() - Math.max(1, planCount.value)) {
      showMessage("warning", t("import.max_schedules", { max: appStore.maxSchedules }));
      temporary.value = true;
    }
  }
};

// importierte, noch nicht übernommene Daten nicht versehentlich verlieren
const onBeforeUnload = (e: BeforeUnloadEvent) => {
  if (!hasUnsavedImport.value) {
    return;
  }
  e.preventDefault();
  // ältere Browser brauchen returnValue
  e.returnValue = "";
};

onMounted(() => window.addEventListener("beforeunload", onBeforeUnload));
onBeforeUnmount(() => window.removeEventListener("beforeunload", onBeforeUnload));
</script>

<template>
  <v-container class="pa-0" fluid>
    <v-dialog v-model="showSelection" max-width="500px">
      <v-card>
        <v-toolbar density="compact" color="dialog-header">
          <v-toolbar-title>{{ t('import.select_beer') }}</v-toolbar-title>
        </v-toolbar>

        <v-card-text>
          <v-container>
            <v-list :items="foundRecipies" @click:select="selectBeer" />
          </v-container>
        </v-card-text>

        <v-card-actions>
          <v-spacer />
          <v-btn color="blue-darken-1" variant="text" min-height="44" @click="showSelection = false">
            {{ t('general.cancel') }}
          </v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-form fast-fail @submit.prevent>
      <v-row>
        <v-file-input :label='t("import.import_beer")' accept=".xml,.json,text/xml,application/json" :multiple="false" v-model="chosenFiles" :hint="t('import.file_hint')" persistent-hint @change="fileSelected" />
      </v-row>
      <v-row>
        <v-col cols="12" sm="6" md="6" lg="3">
          <v-text-field v-model="importedBeer.name" readonly :label='t("import.name")' />
        </v-col>
        <v-col cols="12" md="6">
          <v-switch v-model="temporary" :label='t("import.temporary")' color="green" @change="temporaryChanged" :hint='t("import.temporary_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="3">
          <v-btn color="primary" variant="flat" class="mt-4 mr-2" min-height="44" :loading="uploading" :disabled="uploading || !hasBeer" @click="upload"> {{ t("import.import") }} </v-btn>
        </v-col>
      </v-row>

      <v-row v-if="hasBeer && importedBeer.notes.length > 0">
        <v-col cols="12">
          <v-card class="pa-4" variant="outlined">
            <template v-if="skippedNotes.length > 0">
              <div class="text-subtitle-1 font-weight-bold mb-1">{{ t("import.not_imported_title") }}</div>
              <ul class="notes mb-3">
                <li v-for="(n, i) in skippedNotes" :key="`s-${i}`"><span class="font-weight-medium">{{ n.item }}</span> – <span class="text-medium-emphasis">{{ n.reason }}</span></li>
              </ul>
            </template>
            <template v-if="adjustedNotes.length > 0">
              <div class="text-subtitle-1 font-weight-bold mb-1">{{ t("import.adjusted_title") }}</div>
              <ul class="notes">
                <li v-for="(n, i) in adjustedNotes" :key="`a-${i}`"><span class="font-weight-medium">{{ n.item }}</span> – <span class="text-medium-emphasis">{{ n.reason }}</span></li>
              </ul>
            </template>
          </v-card>
        </v-col>
      </v-row>

      <v-row v-if="hasBeer">
        <v-col cols="12">
          <v-alert type="info" variant="tonal" density="compact">
            <template v-if="importedBeer.mashSteps.length > 0 && importedBeer.boilSteps.length > 0">{{ t("import.plans_hint", { mash: mashName, boil: boilName }) }}</template>
            <template v-else-if="importedBeer.mashSteps.length > 0">{{ t("import.mash_only_hint", { mash: mashName }) }}</template>
            <template v-else-if="importedBeer.boilSteps.length > 0">{{ t("import.boil_only_hint", { boil: boilName }) }}</template>
            <template v-else>{{ t("import.no_plans_hint") }}</template>
          </v-alert>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12">
          <StepEditor v-model="importedBeer.mashSteps" :allow-new="true" :label='t("import.mash_steps")' @reindex="onMashReindex" />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <NotificationEditor v-model="importedBeer.mashNotificationsGrouped" :steps="importedBeer.mashSteps" :boil="false" :allow-new="true" :label='t("import.mash_notifications")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <StepEditor v-model="importedBeer.boilSteps" :allow-new="true" :label='t("import.boil_steps")' @reindex="onBoilReindex" />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <NotificationEditor v-model="importedBeer.boilNotificationsGrouped" :steps="importedBeer.boilSteps" :boil="true" :allow-new="true" :label='t("import.boil_notifications")' />
        </v-col>
      </v-row>
    </v-form>

    <v-snackbar v-model="snackbar" :color="snackbarColor" :timeout="snackbarColor === 'error' ? 8000 : 4000">
      {{ snackbarText }}
      <template v-slot:actions>
        <v-btn variant="text" @click="snackbar = false">{{ t("general.close") }}</v-btn>
      </template>
    </v-snackbar>
  </v-container>
</template>

<style scoped>
.notes {
  padding-left: 20px;
}
.notes li {
  margin-bottom: 4px;
}
</style>
