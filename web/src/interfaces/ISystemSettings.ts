import type TemperatureScale from "@/enums/TemperatureScale";

export interface ISystemSettings {
  onewirePin: number;
  displaySclPin: number;
  displaySdaPin: number;
  displayAddress: number;
  stirPin: number;
  stirButtonPin: number;
  scheduleButtonPin: number;
  nextScheduleButtonPin: number;
  buzzerPin: number;
  buzzerTime: number;
  invertOutputs: boolean;
  mqttUri: string;
  temperatureScale: TemperatureScale;
  // Grainfather-App darf Heizung und Pumpe schalten
  appHeatAllowed: boolean;
  // nur heizen, solange Pumpe/Rührwerk läuft
  heatRequiresPump: boolean;
  // nur senden: "" = keine PIN, "********" = unverändert, sonst 4–8 Ziffern
  apiPin?: string;
  // nur lesen
  apiPinSet?: boolean;
  acceptDefaultApPassword?: boolean;
  // nur lesen: invertOutputs wurde mindestens einmal gespeichert
  outputPolarityConfirmed?: boolean;
}
