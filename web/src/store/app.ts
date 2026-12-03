/* eslint-disable import/prefer-default-export */
/*
 * Einstellungen der Steuerung, die die ganze Oberfläche braucht (Einheit, Pläne, Summer).
 *
 * Früher einmalig beim Start geladen: schlug das fehl (Steuerung noch nicht erreichbar), blieben
 * Einheit und Pläne bis zum Neuladen falsch bzw. leer. Jetzt:
 *  - erneuter Versuch mit wachsendem Abstand, bis es klappt,
 *  - nach jeder Wiederverbindung neu laden (Einstellungen können sich auf einem anderen Gerät
 *    oder durch einen Neustart der Steuerung geändert haben),
 *  - die Einheit kommt laufend aus Data.tempUnit (live store), das hat Vorrang.
 */
import TemperatureScale from "@/enums/TemperatureScale";
import WebConn from "@/helpers/webConn";
import type { IMashSchedule } from "@/interfaces/IMashSchedule";
import { normalizeMashStep } from "@/interfaces/IMashStep";
import { normalizeNotification } from "@/interfaces/INotification";
import type { ISystemSettings } from "@/interfaces/ISystemSettings";
import { defineStore } from "pinia";
import { ref } from "vue";

export const useAppStore = () => {
  const innerStore = defineStore("app", () => {
    const systemSettingsLoaded = ref(false);
    const schedulesLoaded = ref(false);
    const temperatureScale = ref<TemperatureScale>(TemperatureScale.Celsius);
    const tempUnit = ref("°C");
    const rootUrl = ref<string | null>(null);
    const mashSchedules = ref<Array<IMashSchedule>>([]);
    const maxSchedules = ref<number>(10); // atm this is fixed to 10
    const systemSettings = ref<ISystemSettings | null>(null);

    let retryTimer: number | null = null;
    let retryCount = 0;
    let loading = false;

    const setScale = (scale: TemperatureScale) => {
      temperatureScale.value = scale;
      tempUnit.value = scale === TemperatureScale.Fahrenheit ? "°F" : "°C";
    };

    // Einheit aus Data.tempUnit ("C"/"F") übernehmen
    const applyTempUnit = (u: "C" | "F" | null) => {
      if (u === "F" && temperatureScale.value !== TemperatureScale.Fahrenheit) {
        setScale(TemperatureScale.Fahrenheit);
      } else if (u === "C" && temperatureScale.value !== TemperatureScale.Celsius) {
        setScale(TemperatureScale.Celsius);
      }
    };

    async function getMashSchedules(): Promise<boolean> {
      if (rootUrl.value == null) {
        return false;
      }
      const webConn = new WebConn(rootUrl.value);
      const apiResult = await webConn.doPostRequest({ command: "GetMashSchedules", data: null });
      if (!apiResult.success || !Array.isArray(apiResult.data)) {
        return false;
      }
      mashSchedules.value = (apiResult.data as Array<IMashSchedule>).map((s) => ({
        ...s,
        nextSchedule: s.nextSchedule || null,
        steps: Array.isArray(s.steps) ? s.steps.map(normalizeMashStep) : [],
        notifications: Array.isArray(s.notifications) ? s.notifications.map(normalizeNotification) : [],
      }));
      schedulesLoaded.value = true;
      return true;
    }

    async function getSystemSettings(): Promise<boolean> {
      if (rootUrl.value == null || loading) {
        return false;
      }
      loading = true;
      try {
        const webConn = new WebConn(rootUrl.value);
        const apiResult = await webConn.doPostRequest({ command: "GetSystemSettings", data: null });
        if (!apiResult.success || apiResult.data == null) {
          return false;
        }
        systemSettings.value = apiResult.data;
        setScale(apiResult.data.temperatureScale === TemperatureScale.Fahrenheit ? TemperatureScale.Fahrenheit : TemperatureScale.Celsius);
        const schedulesOk = await getMashSchedules();
        systemSettingsLoaded.value = true;
        return schedulesOk;
      } finally {
        loading = false;
      }
    }

    // Laden mit Wiederholung (2 s, 4 s, … max. 30 s), bis Einstellungen und Pläne da sind
    async function loadWithRetry() {
      if (retryTimer != null) {
        window.clearTimeout(retryTimer);
        retryTimer = null;
      }
      const ok = await getSystemSettings();
      if (ok) {
        retryCount = 0;
        return;
      }
      retryCount += 1;
      const delay = Math.min(30000, 2000 * 2 ** Math.min(retryCount - 1, 4));
      retryTimer = window.setTimeout(loadWithRetry, delay);
    }

    return {
      systemSettingsLoaded,
      schedulesLoaded,
      rootUrl,
      temperatureScale,
      tempUnit,
      mashSchedules,
      maxSchedules,
      systemSettings,
      getSystemSettings,
      getMashSchedules,
      loadWithRetry,
      applyTempUnit,
    };
  });

  return innerStore();
};
