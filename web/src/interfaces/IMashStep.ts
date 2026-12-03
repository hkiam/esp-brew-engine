export type PumpMode = "keep" | "on" | "off";

export interface IMashStep {
  index: number;
  name: string;
  temperature: number;
  // Aufheizzeit (min)
  stepTime: number;
  // Rast-/Haltezeit (min)
  time: number;
  // Rastzeit beginnt erst, wenn die Temperatur erreicht ist
  extendStepTimeIfNeeded: boolean;
  allowBoost: boolean;
  // bei erreichter Temperatur (bzw. strikeTemp) halten und auf "Bestätigen" warten (z. B. Malz zugeben)
  waitForConfirm: boolean;
  // Einmaischtemperatur, 0 = keine; nur zusammen mit waitForConfirm
  strikeTemp: number;
  // nach der Rastzeit Temperatur halten, bis bestätigt wird (z. B. Läutern)
  confirmAtEnd: boolean;
  // Pumpe/Rührwerk zu Beginn der Rast
  pump: PumpMode;
}

export const defaultMashStep: IMashStep = {
  index: 0,
  name: "New Step",
  temperature: 0,
  stepTime: 0,
  time: 0,
  extendStepTimeIfNeeded: true,
  allowBoost: false,
  waitForConfirm: false,
  strikeTemp: 0,
  confirmAtEnd: false,
  pump: "keep",
};

// ältere Pläne (vor den neuen Feldern) mit Standardwerten ergänzen
export const normalizeMashStep = (s: Partial<IMashStep>): IMashStep => ({
  ...defaultMashStep,
  ...s,
  waitForConfirm: s.waitForConfirm === true,
  strikeTemp: typeof s.strikeTemp === "number" && Number.isFinite(s.strikeTemp) ? s.strikeTemp : 0,
  confirmAtEnd: s.confirmAtEnd === true,
  pump: s.pump === "on" || s.pump === "off" ? s.pump : "keep",
});
