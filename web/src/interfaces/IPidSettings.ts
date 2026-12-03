export interface IPidSettings {
  kP: number;
  kI: number;
  kD: number;
  boilkP: number;
  boilkI: number;
  boilkD: number;
  pidLoopTime: number;
  stepInterval: number;
  // alt (Prozent), wird nur unverändert mitgesendet; ersetzt durch boostOffsetK
  boostModeUntil: number;
  // Boost endet so viele Kelvin unter dem Ziel (1–30)
  boostOffsetK: number;
  // Siedepunkt in °C (80–105); Schritte mit Ziel ≥ Siedepunkt werden darauf begrenzt
  boilTemperature: number;
  // feste Kochleistung in % (10–100), ersetzt beim Kochen den PID
  boilPower: number;
  // Sicherheitsgrenzen
  maxBoilMinutes: number;
  maxRunHours: number;
  maxOvertimeMinutes: number;
  // Kesselvolumen in Litern (0 = unbekannt)
  kettleVolumeL: number;
}
