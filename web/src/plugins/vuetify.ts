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
import { ThemeDefinition, createVuetify } from "vuetify";

import { de, en, nl } from "vuetify/locale";
import { getBrowserLocale } from "@/helpers/locale";

// icons via @mdi/js so we only include the used
import { aliases, mdi } from "vuetify/iconsets/mdi-svg";

const shared = {
  error: "#EF4444",
  info: "#38BDF8",
  success: "#22C55E",
  warning: "#F59E0B",
};

const themeLight: ThemeDefinition = {
  dark: false,
  colors: {
    background: "#F4F5F7",
    surface: "#FFFFFF",
    "surface-variant": "#3B3F46",
    "surface-bright": "#FFFFFF",
    "surface-light": "#ECEEF1",
    primary: "#D97706",
    "primary-darken-1": "#B45309",
    "dialog-header": "#D97706",
    secondary: "#0D9488",
    "secondary-darken-1": "#0F766E",
    heat: "#EA580C",
    target: "#0D9488",
    ...shared,
    info: "#0284C7",
    success: "#16A34A",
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
