/**
 * main.ts
 *
 * Bootstraps Vuetify and other plugins then mounts the App`
 */

// Composables
import { createApp } from "vue";

import { createI18n } from "vue-i18n";

// Import translations
import de from "../locales/de.json";
import en from "../locales/en.json";
import nl from "../locales/nl.json";

// Plugins
import { registerPlugins } from "@/plugins";
import App from "./App.vue";
import { getBrowserLocale } from "./helpers/locale";
import WebConn from "./helpers/webConn";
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

// Call the store so it can already get system settings
const appStore = useAppStore();
appStore.rootUrl = rootUrl;
appStore.getSystemSettings();

// Live-Daten global pollen (Kopfzeile, Hinweise auf allen Seiten)
useLiveStore().start(webConn);

app.use(i18n);
app.mount("#app");
