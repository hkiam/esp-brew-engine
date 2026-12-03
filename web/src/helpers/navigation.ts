// Navigationsstruktur (Seitenleiste am Desktop, "Mehr"-Seite am Handy)
import {
  mdiAltimeter,
  mdiCellphoneCog,
  mdiFire,
  mdiHeatingCoil,
  mdiImport,
  mdiReceiptTextClock,
  mdiThermometer,
  mdiTune,
  mdiWifi,
  mdiWrenchCogOutline,
} from "@mdi/js";

export interface INavItem {
  icon: string;
  title: string; // i18n-Schlüssel
  subtitle?: string; // i18n-Schlüssel
  to: string;
}
export interface INavGroup {
  title: string;
  items: Array<INavItem>;
}

export const navGroups: Array<INavGroup> = [
  {
    title: "links.brewing",
    items: [
      { icon: mdiFire, title: "links.control", subtitle: "links.control_sub", to: "/control" },
      { icon: mdiReceiptTextClock, title: "links.schedules", subtitle: "links.schedules_sub", to: "/mashschedules" },
      { icon: mdiImport, title: "links.import", subtitle: "links.import_sub", to: "/import" },
    ],
  },
  {
    title: "links.settings",
    items: [
      { icon: mdiTune, title: "links.pid_settings", subtitle: "links.pid_settings_sub", to: "/pidsettings" },
      { icon: mdiThermometer, title: "links.temp_settings", subtitle: "links.temp_settings_sub", to: "/tempsettings" },
      { icon: mdiHeatingCoil, title: "links.heater", subtitle: "links.heater_sub", to: "/heaterSettings" },
      { icon: mdiWifi, title: "links.wifi", subtitle: "links.wifi_sub", to: "/wifiSettings" },
      { icon: mdiWrenchCogOutline, title: "links.system", subtitle: "links.system_sub", to: "/systemSettings" },
      { icon: mdiCellphoneCog, title: "links.client", subtitle: "links.client_sub", to: "/clientSettings" },
    ],
  },
  {
    title: "links.tools",
    items: [{ icon: mdiAltimeter, title: "links.refractometer", subtitle: "links.refractometer_sub", to: "/refractometer" }],
  },
];
