/**
 * main.ts
 *
 * Bootstraps Vuetify and other plugins then mounts the App`
 */

// Composables
import { createApp, watch } from "vue";

import { createI18n } from "vue-i18n";

// Import translations
import de from "../locales/de.json";
import en from "../locales/en.json";
import nl from "../locales/nl.json";

// Plugins
import { registerPlugins } from "@/plugins";
import App from "./App.vue";
import { getBrowserLocale } from "./helpers/locale";
import WebConn, { connectionOk } from "./helpers/webConn";
import { useAppStore } from "./store/app";
import { useLiveStore } from "./store/live";
import "./styles/main.css";

// Configure i18n
const i18n = createI18n({
  locale: getBrowserLocale({ countryCodeOnly: true }),
  fallbackLocale: "en",
  messages: { de, en, nl },
  legacy: false,
});

const app = createApp(App);

// registriert Vuetify, Router und Pinia (früher zusätzlich eine zweite Pinia-Instanz)
registerPlugins(app);

const rootUrl = `${window.location.origin}/`;

// Entwicklung: der Vite-Dev-Server leitet /api an den ESP weiter (BREW_TARGET) oder simuliert ihn (MOCK=1)

const webConn = new WebConn(rootUrl);
app.provide("webConn", webConn);

// Einstellungen und Pläne laden (mit Wiederholung, bis die Steuerung antwortet)
const appStore = useAppStore();
appStore.rootUrl = rootUrl;
appStore.loadWithRetry();

// Live-Daten global pollen (Kopfzeile, Hinweise auf allen Seiten)
const live = useLiveStore();
live.start(webConn);

// Einheit laufend aus Data.tempUnit übernehmen
watch(
  () => live.tempUnit,
  (u) => appStore.applyTempUnit(u),
);

// Nach einer Wiederverbindung Einstellungen und Pläne neu laden (Steuerung kann neu gestartet
// oder auf einem anderen Gerät umgestellt worden sein)
watch(connectionOk, (ok, before) => {
  if (ok && before === false) {
    appStore.loadWithRetry();
  }
});

app.use(i18n);
app.mount("#app");
