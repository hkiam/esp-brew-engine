export interface IPidSettings {
  kP: number;
  kI: number;
  kD: number;
  boilkP: number;
  boilkI: number;
  boilkD: number;
  pidLoopTime: number;
  stepInterval: number;
  boostModeUntil: number;
  // Siedepunkt in °C (80–105); Schritte mit Ziel ≥ Siedepunkt werden darauf begrenzt
  boilTemperature: number;
  // feste Kochleistung in % (10–100), ersetzt beim Kochen den PID
  boilPower: number;
}
