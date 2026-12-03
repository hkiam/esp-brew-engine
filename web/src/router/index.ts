// Composables
import { createRouter, createWebHistory } from "vue-router";

// meta.title: i18n-Schlüssel für die Kopfzeile, meta.wide: Seite nutzt die volle Breite,
// meta.bare: ohne Navigation (Kesselansicht)
const routes = [
  {
    path: "/",
    component: () => import("@/layouts/default/View.vue"),
    children: [
      { path: "", name: "Home", component: () => import("@/views/Control.vue"), meta: { title: "links.control", wide: true } },
      { path: "control", name: "Control", component: () => import("@/views/Control.vue"), meta: { title: "links.control", wide: true } },
      { path: "kettle", name: "Kettle", component: () => import("@/views/Kettle.vue"), meta: { title: "kettle.title", bare: true } },
      { path: "more", name: "More", component: () => import("@/views/More.vue"), meta: { title: "links.more" } },
      { path: "import", name: "Import", component: () => import("@/views/Import.vue"), meta: { title: "links.import" } },
      { path: "refractometer", name: "Refractometer", component: () => import("@/views/Refractometer.vue"), meta: { title: "links.refractometer" } },
      { path: "mashschedules", name: "MashSchedules", component: () => import("@/views/MashSchedules.vue"), meta: { title: "links.schedules" } },
      { path: "pidsettings", name: "PidSettings", component: () => import("@/views/PidSettings.vue"), meta: { title: "links.pid_settings" } },
      { path: "tempsettings", name: "TempSettings", component: () => import("@/views/TempSettings.vue"), meta: { title: "links.temp_settings" } },
      { path: "wifiSettings", name: "WifiSettings", component: () => import("@/views/WifiSettings.vue"), meta: { title: "links.wifi" } },
      { path: "systemSettings", name: "SystemSettings", component: () => import("@/views/SystemSettings.vue"), meta: { title: "links.system" } },
      { path: "heaterSettings", name: "HeaterSettings", component: () => import("@/views/HeaterSettings.vue"), meta: { title: "links.heater" } },
      { path: "clientSettings", name: "ClientSettings", component: () => import("@/views/ClientSettings.vue"), meta: { title: "links.client" } },
      { path: ":pathMatch(.*)*", redirect: "/" },
    ],
  },
];

const router = createRouter({
  history: createWebHistory(process.env.BASE_URL),
  routes,
  scrollBehavior: () => ({ top: 0 }),
});

export default router;
