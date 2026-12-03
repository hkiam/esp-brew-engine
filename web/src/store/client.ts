/* eslint-disable import/prefer-default-export */
import type { IClientSettings } from "@/interfaces/IClientSettings";
import { defineStore } from "pinia";
import { ref } from "vue";

const defaultClientSettings: IClientSettings = {
  beepEnabled: true,
  beepVolume: 0.7,
  speechEnabled: false,
  speechVolume: 0.5,
  speechRate: 0.7,
  voiceUri: null,
  darkMode: true,
  keepAwake: false,
};

export const useClientStore = () => {
  const innerStore = defineStore("client", () => {
    const clientSettingsLoaded = ref(false);
    const clientSettings = ref<IClientSettings>({ ...defaultClientSettings });

    async function getLocalSettings() {
      try {
        const jsonSettings = localStorage.getItem("clientSettings");
        // ältere gespeicherte Einstellungen um neue Felder ergänzen
        clientSettings.value = jsonSettings != null ? { ...defaultClientSettings, ...JSON.parse(jsonSettings) } : { ...defaultClientSettings };
      } catch {
        clientSettings.value = { ...defaultClientSettings };
      }
      clientSettingsLoaded.value = true;
    }

    async function saveLocalSettings() {
      try {
        localStorage.setItem("clientSettings", JSON.stringify(clientSettings.value));
      } catch {
        /* Speicher gesperrt (privater Modus): gilt dann nur bis zum Neuladen */
      }
    }

    return {
      clientSettingsLoaded,
      getLocalSettings,
      saveLocalSettings,
      clientSettings,
    };
  });

  const s = innerStore();

  // load client settings when possible
  if (!s.clientSettingsLoaded) {
    s.getLocalSettings();
  }
  return s;
};
