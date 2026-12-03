// Schritt des laufenden Plans (GetRunningSchedule)
export interface IExecutionStep {
  temperature: number;
  // Zeitpunkt (Unix-Sekunden der Steuerung)
  time: number;
  extendIfNeeded: boolean;
  name?: string;
  hold?: boolean;
  // Index der Rast im Plan (IMashStep.index-Reihenfolge, 0-basiert)
  mashStep?: number;
  cooling?: boolean;
}
