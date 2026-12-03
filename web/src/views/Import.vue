<script lang="ts" setup>
import ImportedBeer from "@/classes/ImportedBeer";
import NotificationEditor from "@/components/NotificationEditor.vue";
import StepEditor from "@/components/StepEditor.vue";
import TemperatureScale from "@/enums/TemperatureScale";
import { groupBy } from "@/helpers/grouping";
import WebConn from "@/helpers/webConn";
import { IImportedBeer } from "@/interfaces/IImportedBeer";
import { IMashSchedule } from "@/interfaces/IMashSchedule";
import { IMashStep } from "@/interfaces/IMashStep";
import { INotification } from "@/interfaces/INotification";
import { ITitleValue } from "@/interfaces/ITitleValue";
import { useAppStore } from "@/store/app";
import { inject, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const webConn = inject<WebConn>("webConn");
const appStore = useAppStore();

// Grenzen der Firmware (validateSchedule)
const MAX_STEPS = 30;
const MAX_NOTIFICATIONS = 50;

const chosenFiles = ref<Array<File>>([]);
const fileData = ref<any>();

const xmlDoc = ref<Document>();
const foundRecipies = ref<Array<ITitleValue>>();
const showSelection = ref(false);

const temporary = ref(true);
const uploading = ref(false);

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
});

const importedBeer = ref<IImportedBeer>(emptyBeer());

// verständliche Fehlermeldung beim Einlesen (statt TypeError bei fehlenden Elementen)
class ImportError extends Error {}

// erstes Element mit diesem Namen; direkte Kinder haben Vorrang (z. B. NAME des Rezepts vs. NAME des Stils)
const childElement = (parent: Element, tag: string): Element | null => {
  const direct = Array.from(parent.children).find((c) => c.tagName.toUpperCase() === tag);
  if (direct != null) {
    return direct;
  }
  const all = parent.getElementsByTagName(tag);
  return all.length > 0 ? all[0] : null;
};

const childText = (parent: Element, tag: string): string | null => {
  const el = childElement(parent, tag);
  if (el == null || el.textContent == null) {
    return null;
  }
  return el.textContent.trim();
};

// Zahl lesen (BeerXML erlaubt Nachkommastellen, früher parseInt -> 63.5 wurde 63)
const childNumber = (parent: Element, tag: string, fallback = 0): number => {
  const text = childText(parent, tag);
  if (text == null || text === "") {
    return fallback;
  }
  const n = Number.parseFloat(text);
  return Number.isFinite(n) ? n : fallback;
};

const childElements = (parent: Element, listTag: string, itemTag: string): Array<Element> => {
  const list = childElement(parent, listTag);
  if (list == null) {
    return [];
  }
  return Array.from(list.getElementsByTagName(itemTag));
};

// BeerXML-Temperaturen sind immer °C; im °F-Modus umrechnen (eine Nachkommastelle)
const toDeviceTemperature = (celsius: number): number => {
  if (appStore.temperatureScale === TemperatureScale.Fahrenheit) {
    // Fahrenheit = (Celsius * 1.8) + 32
    return Math.round((celsius * 1.8 + 32) * 10) / 10;
  }
  return Math.round(celsius * 10) / 10;
};

// BeerXML-Gewichte sind in kg
const toGrams = (kg: number): number => Math.round(kg * 1000 * 10) / 10;

const amountText = (grams: number, name: string | null) => t("import.amount_of", { amount: grams, name: name ?? "" });

const groupNotifications = (notifications: Array<INotification>): Array<INotification> => {
  const result: Array<INotification> = [];
  const grouped = groupBy(notifications, (n) => n.timeFromStart);
  grouped.forEach((group, key) => {
    if (group.length === 1) {
      // only one so just add
      result.push(group[0]);
      return;
    }

    // else combine
    let newName = "";
    let newMessage = "";
    let buzzer = false;

    group.forEach((notification) => {
      // when not yet in name add
      if (newName.indexOf(notification.name) === -1) {
        if (newName === "") {
          newName = notification.name;
        } else {
          newName += ` / ${notification.name}`;
        }
      }
      newMessage += `${notification.message}\n`;

      if (notification.buzzer) {
        buzzer = true;
      }
    });

    result.push({
      name: newName,
      message: newMessage,
      timeFromStart: key,
      timePoint: 0,
      buzzer,
    });
  });
  return result;
};

const parseBeer = (beerToImport: Element) => {
  const beer = new ImportedBeer();
  beer.name = childText(beerToImport, "NAME") || t("import.unnamed");

  // Convert Mash Steps
  const mash = childElement(beerToImport, "MASH");
  if (mash == null) {
    throw new ImportError(t("import.no_mash"));
  }
  const mashSteps = childElements(mash, "MASH_STEPS", "MASH_STEP");
  if (mashSteps.length === 0) {
    throw new ImportError(t("import.no_mash_steps"));
  }

  const boilTime = Math.round(childNumber(beerToImport, "BOIL_TIME", 0));
  let totalMashTime = 0;
  let grainAddTime = 0;

  for (let i = 0; i < mashSteps.length; i += 1) {
    const step = mashSteps[i];

    const stepType = childText(step, "TYPE");
    if (stepType !== "Temperature" && stepType !== "Infusion") {
      continue;
    }

    const stepName = childText(step, "NAME") || t("import.step_name", { nr: i + 1 });

    const stepTime = Math.round(childNumber(step, "STEP_TIME", 0));

    // it seems some xml's like brewfather don't always include RAMP_TIME
    const stepStepTime = Math.round(childNumber(step, "RAMP_TIME", 0));

    if (childText(step, "STEP_TEMP") == null) {
      throw new ImportError(t("import.invalid_step", { name: stepName }));
    }
    const stepTemperature = toDeviceTemperature(childNumber(step, "STEP_TEMP", 0)); // always in degree C

    const mashStep: IMashStep = {
      index: i,
      name: stepName,
      temperature: stepTemperature,
      stepTime: stepStepTime,
      time: stepTime,
      extendStepTimeIfNeeded: true,
      allowBoost: i === 0,
    };
    beer.mashSteps.push(mashStep);

    // add start sparge notifiation, sprage type doesn't exist yet in beerxml
    if (stepName.toLowerCase().indexOf("sparge") > -1) {
      const notification: INotification = {
        name: t("import.sparge"),
        message: t("import.start_sparge"),
        timeFromStart: totalMashTime, // time is start of this step
        timePoint: 0,
        buzzer: true,
        done: false,
      };

      beer.mashNotifications.push(notification);
    }

    totalMashTime += stepStepTime + stepTime;

    // grain add time is first step time
    if (i === 0) {
      grainAddTime = stepStepTime;
    }
  }

  if (beer.mashSteps.length === 0) {
    throw new ImportError(t("import.no_mash_steps"));
  }

  // Add grain add Notification
  const fermentables = childElements(beerToImport, "FERMENTABLES", "FERMENTABLE");
  if (fermentables.length > 0) {
    let fermentablesText = "";
    let lateBoilText = "";

    for (const fermentable of fermentables) {
      const fermentableName = childText(fermentable, "NAME");
      const fermentableAmount = toGrams(childNumber(fermentable, "AMOUNT", 0));

      let isMashedString: string | null = childText(fermentable, "RECOMMEND_MASH");
      if (isMashedString == null) {
        // brewfather seems to use non standard NOT_FERMENTABLE tag
        isMashedString = childText(fermentable, "NOT_FERMENTABLE");
      }
      const isMashed = isMashedString != null && isMashedString.toLowerCase() === "true";

      const afterBoilString = childText(fermentable, "ADD_AFTER_BOIL");
      const afterBoil = afterBoilString != null && afterBoilString.toLowerCase() === "true";

      if (isMashed) {
        fermentablesText += `${amountText(fermentableAmount, fermentableName)}\n`;
      } else if (afterBoil) {
        lateBoilText += `${amountText(fermentableAmount, fermentableName)}\n`;
      }
    }

    if (fermentablesText !== "") {
      beer.mashNotifications.push({
        name: t("import.fermentables"),
        message: fermentablesText,
        timeFromStart: grainAddTime,
        timePoint: 0,
        buzzer: true,
      });
    }

    if (lateBoilText !== "") {
      beer.boilNotifications.push({
        name: t("import.late_additions"),
        message: lateBoilText,
        timeFromStart: boilTime,
        timePoint: 0,
        buzzer: true,
      });
    }
  }

  // Convert Boil Steps
  let boilTempC = 100;

  // Some beerxmls seems to include eqyuipent that can contain biol settings in C
  const equipment = childElement(beerToImport, "EQUIPMENT");
  if (equipment != null) {
    const bp = childNumber(equipment, "BOILING_POINT", 0);
    if (bp > 0) {
      boilTempC = bp;
    }
  }

  beer.boilSteps.push({
    index: 0,
    name: t("import.boil"),
    temperature: toDeviceTemperature(boilTempC),
    stepTime: 0,
    time: boilTime,
    extendStepTimeIfNeeded: true,
    allowBoost: true,
  });

  // Convert Hops to Notifications
  const hops = childElements(beerToImport, "HOPS", "HOP");
  for (const hop of hops) {
    const hopUse = childText(hop, "USE") || "";

    // we don't run that long, dry hop is not our job
    if (hopUse === "Dry Hop" || hopUse === "Dry") {
      continue;
    }

    const hopName = childText(hop, "NAME");
    const hopAmount = toGrams(childNumber(hop, "AMOUNT", 0));
    const hopInfusTime = Math.round(childNumber(hop, "TIME", 0)); // this is not the add time but the infusion time

    if (hopUse === "Boil") {
      beer.boilNotifications.push({
        name: t("import.hop"),
        message: amountText(hopAmount, hopName),
        timeFromStart: Math.max(0, boilTime - hopInfusTime),
        timePoint: 0,
        buzzer: true,
      });
    } else if (hopUse === "Mash") {
      beer.mashNotifications.push({
        name: t("import.hop"),
        message: amountText(hopAmount, hopName),
        timeFromStart: Math.max(0, totalMashTime - hopInfusTime),
        timePoint: 0,
        buzzer: true,
      });
    }
  }

  // Convert Misc like herbs etc
  const miscs = childElements(beerToImport, "MISCS", "MISC");
  for (const misc of miscs) {
    const miscUse = childText(misc, "USE") || "";

    if (miscUse === "Primary") {
      continue;
    }

    const miscName = childText(misc, "NAME");
    const miscType = childText(misc, "TYPE") || t("import.misc");
    const miscInfusTime = Math.round(childNumber(misc, "TIME", 0)); // this is not the add time but the infusion time
    const miscAmount = toGrams(childNumber(misc, "AMOUNT", 0));

    if (miscUse === "Boil") {
      beer.boilNotifications.push({
        name: miscType,
        message: amountText(miscAmount, miscName),
        timeFromStart: Math.max(0, boilTime - miscInfusTime),
        timePoint: 0,
        buzzer: true,
      });
    } else if (miscUse === "Mash") {
      beer.mashNotifications.push({
        name: miscType,
        message: amountText(miscAmount, miscName),
        timeFromStart: 0,
        timePoint: 0,
        buzzer: true,
      });
    }
  }

  // we need to group our notifications on time and merge
  beer.mashNotificationsGrouped = groupNotifications(beer.mashNotifications);
  beer.boilNotificationsGrouped = groupNotifications(beer.boilNotifications);

  importedBeer.value = beer;

  if (beer.mashSteps.length > MAX_STEPS || beer.mashNotificationsGrouped.length > MAX_NOTIFICATIONS || beer.boilNotificationsGrouped.length > MAX_NOTIFICATIONS) {
    showMessage("warning", t("import.too_many_entries", { steps: MAX_STEPS, notifications: MAX_NOTIFICATIONS }));
  }
};

// Einlesen absichern: unerwartetes Format -> verständliche Meldung statt Absturz
const tryParseBeer = (beerToImport: Element) => {
  try {
    parseBeer(beerToImport);
  } catch (error: any) {
    importedBeer.value = emptyBeer();
    if (error instanceof ImportError) {
      showMessage("error", error.message);
    } else {
      console.error(error);
      showMessage("error", t("import.parse_error", { error: String(error?.message ?? error) }));
    }
  }
};

const parseFile = () => {
  try {
    const parser = new DOMParser();
    const doc = parser.parseFromString(fileData.value, "text/xml");

    if (doc.getElementsByTagName("parsererror").length > 0) {
      showMessage("error", t("import.invalid_xml"));
      return;
    }
    xmlDoc.value = doc;

    const recipes = doc.getElementsByTagName("RECIPE");
    if (recipes.length === 0) {
      showMessage("warning", t("import.no_recipes"));
    } else if (recipes.length === 1) {
      tryParseBeer(recipes[0]);
    } else {
      foundRecipies.value = [];

      for (let i = 0; i < recipes.length; i += 1) {
        const name = childText(recipes[i], "NAME");
        foundRecipies.value.push({
          title: name || t("import.unnamed"),
          value: i,
        });
      }

      // Show dialog to select a beer
      showSelection.value = true;
    }
  } catch (error: any) {
    console.error(error);
    showMessage("error", t("import.parse_error", { error: String(error?.message ?? error) }));
  }
};

const selectBeer = (args: any) => {
  if (xmlDoc.value == null) {
    return;
  }

  showSelection.value = false;

  if (args.id > -1) {
    const beer = xmlDoc.value.getElementsByTagName("RECIPE")[args.id];
    if (beer != null) {
      tryParseBeer(beer);
    }
  }
};

const fileSelected = (event: any) => {
  if (chosenFiles.value == null || chosenFiles.value.length === 0) {
    showMessage("warning", t("import.no_file_choosen"));
    return;
  }

  const file: Blob = chosenFiles.value[0];
  const reader = new FileReader();
  reader.onload = () => {
    fileData.value = reader.result;
    parseFile();
  };
  reader.onerror = () => {
    showMessage("error", t("import.read_error"));
  };
  reader.readAsText(file);
};

const refreshAppStoreSchedules = async () => {
  await appStore.getMashSchedules();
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

  if (importedBeer.value == null || importedBeer.value.name == null || importedBeer.value.name === "") {
    showMessage("warning", t("import.import_first"));
    return;
  }

  const mashName = `${importedBeer.value.name} (Mash)`;
  const boilName = `${importedBeer.value.name} (Boil)`;

  const newMashSchedule: IMashSchedule = {
    name: mashName,
    boil: false,
    temporary: temporary.value,
    steps: [...importedBeer.value.mashSteps],
    notifications: [...importedBeer.value.mashNotificationsGrouped],
  };

  const newBoilSchedule: IMashSchedule = {
    name: boilName,
    boil: true,
    temporary: temporary.value,
    steps: [...importedBeer.value.boilSteps],
    notifications: [...importedBeer.value.boilNotificationsGrouped],
  };

  uploading.value = true;
  try {
    const result = await sendSchedule(newMashSchedule);
    if (result === undefined || !result.success) {
      const msg = result?.message ? `${t("import.mash_failed")}: ${result.message}` : t("import.mash_failed");
      showMessage("error", msg);
      return;
    }

    const result2 = await sendSchedule(newBoilSchedule);
    if (result2 === undefined || !result2.success) {
      const msg = result2?.message ? `${t("import.boil_failed")}: ${result2.message}` : t("import.boil_failed");
      showMessage("error", msg);
      refreshAppStoreSchedules();
      return;
    }

    showMessage("success", t("import.imported"));
    refreshAppStoreSchedules();
  } finally {
    uploading.value = false;
  }
};

const temporaryChanged = () => {
  // we need to check if we have reached our max
  if (!temporary.value) {
    const mashName = `${importedBeer.value.name} (Mash)`;
    const boilName = `${importedBeer.value.name} (Boil)`;

    const count = appStore.mashSchedules.filter((s) => s.name !== mashName && s.name !== boilName).length;
    if (count > appStore.maxSchedules.valueOf() - 2) {
      showMessage("warning", t("import.max_schedules", { max: appStore.maxSchedules }));
      temporary.value = true;
    }
  }
};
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
          <v-btn color="blue-darken-1" variant="text" @click="showSelection = false">
            {{ t('general.cancel') }}
          </v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-form fast-fail @submit.prevent>
      <v-row>
        <v-file-input :label='t("import.import_beer")' accept=".xml,text/xml" :multiple="false" v-model="chosenFiles" @change="fileSelected" />
      </v-row>
      <v-row>
        <v-col cols="12" sm="6" md="6" lg="3">
          <v-text-field v-model="importedBeer.name" readonly :label='t("import.name")' />
        </v-col>
        <v-col cols="12" md="6">
          <v-switch v-model="temporary" :label='t("import.temporary")' color="green" @change="temporaryChanged" :hint='t("import.temporary_tooltip")' persistent-hint />
        </v-col>
        <v-col cols="12" md="3">
          <v-btn color="primary" variant="flat" class="mt-4 mr-2" :loading="uploading" :disabled="uploading" @click="upload"> {{ t("import.import") }} </v-btn>
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <StepEditor v-model="importedBeer.mashSteps" :items-per-page="10" :allow-new="true" :label='t("import.mash_steps")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <NotificationEditor v-model="importedBeer.mashNotificationsGrouped" :items-per-page="10" :allow-new="true" :label='t("import.mash_notifications")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <StepEditor v-model="importedBeer.boilSteps" :items-per-page="10" :allow-new="true" :label='t("import.boil_steps")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <NotificationEditor v-model="importedBeer.boilNotificationsGrouped" :items-per-page="10" :allow-new="true" :label='t("import.boil_notifications")' />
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
