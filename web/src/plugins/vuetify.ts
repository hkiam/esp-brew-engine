/**
 * plugins/vuetify.ts
 *
 * Theme und Komponenten-Defaults. Ruhige, dunkle Flächen mit einem warmen Bernstein als Akzent
 * (Bier/Hitze), Türkis für den Sollwert. Kontraste sind auf Lesbarkeit am Kessel ausgelegt
 * (Abstand, Dampf, Handy in der Hand).
 */

// Styles
import "vuetify/styles";

// Composables
import { type ThemeDefinition, createVuetify } from "vuetify";

import { getBrowserLocale } from "@/helpers/locale";
import { de, en, nl } from "vuetify/locale";

// icons via @mdi/js so we only include the used
import { aliases, mdi } from "vuetify/iconsets/mdi-svg";

// Akzente des dunklen Themes (auf dunklem Grund kontrastreich genug)
const shared = {
  error: "#EF4444",
  info: "#38BDF8",
  success: "#22C55E",
  warning: "#F59E0B",
};

/*
 * Helles Theme: alle Farben, die auch als Textfarbe vorkommen (text-warning, text-primary, Chips,
 * Alerts im Tonal-Stil), haben mindestens 4,5:1 Kontrast gegen Weiß (WCAG AA). Die hellen
 * Akzenttöne des dunklen Themes (#F59E0B, #22C55E …) erreichen auf Weiß nur 2–3:1.
 */
const themeLight: ThemeDefinition = {
  dark: false,
  colors: {
    background: "#F4F5F7",
    surface: "#FFFFFF",
    "surface-variant": "#3B3F46",
    "surface-bright": "#FFFFFF",
    "surface-light": "#ECEEF1",
    primary: "#B45309", // 5,0:1
    "primary-darken-1": "#92400E",
    "dialog-header": "#B45309",
    secondary: "#0F766E", // 5,5:1
    "secondary-darken-1": "#115E59",
    heat: "#C2410C", // 5,2:1
    target: "#0F766E",
    error: "#B91C1C", // 6,5:1
    info: "#0369A1", // 5,9:1
    success: "#15803D", // 5,0:1
    warning: "#A16207", // 4,9:1
    // Textvarianten (in Komponenten per rgb(var(--v-theme-*-text)) genutzt)
    "primary-text": "#B45309",
    "warning-text": "#A16207",
    "target-text": "#0F766E",
  },
  variables: {
    "border-color": "#1F2937",
    "border-opacity": 0.1,
  },
};

const themeDark: ThemeDefinition = {
  dark: true,
  colors: {
    background: "#0E1013",
    surface: "#171A1F",
    "surface-variant": "#C8CCD3",
    "surface-bright": "#20242B",
    "surface-light": "#22262D",
    primary: "#F5A524",
    "primary-darken-1": "#D98B0B",
    "dialog-header": "#F5A524",
    secondary: "#2DD4BF",
    "secondary-darken-1": "#14B8A6",
    heat: "#FB923C",
    target: "#2DD4BF",
    ...shared,
    "primary-text": "#F5A524",
    "warning-text": "#F59E0B",
    "target-text": "#2DD4BF",
  },
  variables: {
    "border-color": "#FFFFFF",
    "border-opacity": 0.08,
  },
};

// https://vuetifyjs.com/en/introduction/why-vuetify/#feature-guides
export default createVuetify({
  theme: {
    defaultTheme: "dark",
    themes: {
      light: themeLight,
      dark: themeDark,
    },
  },
  defaults: {
    VCard: { rounded: "xl", elevation: 0, border: true },
    VBtn: { rounded: "lg", class: "text-none font-weight-medium", style: "letter-spacing: 0" },
    VTextField: { variant: "outlined", density: "comfortable", color: "primary" },
    VSelect: { variant: "outlined", density: "comfortable", color: "primary" },
    VAutocomplete: { variant: "outlined", density: "comfortable", color: "primary" },
    VTextarea: { variant: "outlined", density: "comfortable", color: "primary" },
    VCheckbox: { color: "primary", density: "comfortable" },
    VSwitch: { color: "primary", inset: true, density: "comfortable" },
    VSlider: { color: "primary" },
    VRangeSlider: { color: "primary" },
    VAlert: { rounded: "xl", variant: "tonal" },
    VChip: { rounded: "lg" },
    VDialog: { scrollable: true },
    VSnackbar: { rounded: "lg", location: "bottom" },
    VList: { bgColor: "transparent" },
    // Tabellen: keine Seitenumbrüche (wenige Einträge), am Handy als gestapelte Zeilen
    VDataTable: { density: "comfortable", itemsPerPage: -1, hideDefaultFooter: true, mobileBreakpoint: "sm" },
  },
  // Texte der Vuetify-Komponenten (z. B. "Keine Daten") in der Browsersprache
  locale: {
    locale: ["de", "nl"].includes(getBrowserLocale({ countryCodeOnly: true }) ?? "") ? getBrowserLocale({ countryCodeOnly: true }) : "en",
    fallback: "en",
    messages: { de, en, nl },
  },
  icons: {
    defaultSet: "mdi",
    aliases,
    sets: {
      mdi,
    },
  },
});
