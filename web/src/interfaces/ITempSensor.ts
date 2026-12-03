export interface ITempSensor {
  id: string; // js doesn't support uint64_t, so we convert to string
  color: string;
  name: string;
  show: boolean;
  useForControl: boolean;
  connected: boolean;
  // in K (°C-Skala), ±10
  compensateAbsolute: number;
  // Faktor 0,8–1,2
  compensateRelative: number;
  lastTemp: number;
  // letzter unkompensierter Messwert in °C
  rawTemp?: number | null;
}
