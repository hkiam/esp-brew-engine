/*
 * Zahleneingaben sicher auswerten.
 *
 * Hintergrund: v-model.number auf type="number" liefert bei leerem Feld "" (bzw. 0 nach Number("")),
 * und Komma-Eingaben ("65,5") wurden je nach Browser verworfen. Ein leeres oder ungültiges Feld darf
 * nie als 0 an die Steuerung gehen. Diese Funktion liefert null für alles, was keine gültige Zahl im
 * erlaubten Bereich ist; der Aufrufer sendet dann nichts.
 */
export interface INumberRule {
  min?: number;
  max?: number;
  // untere Grenze ausschließen (z. B. Sollwert > 0)
  minExclusive?: boolean;
  // nur ganze Zahlen
  integer?: boolean;
  // leeres Feld als null erlauben (sonst ungültig)
  optional?: boolean;
}

// Text -> Zahl; akzeptiert Komma und Punkt als Dezimaltrenner, sonst null
export const parseDecimal = (input: unknown): number | null => {
  if (typeof input === "number") {
    return Number.isFinite(input) ? input : null;
  }
  if (typeof input !== "string") {
    return null;
  }
  const s = input.trim().replace(/\s/g, "").replace(",", ".");
  // nur ein optionales Vorzeichen, Ziffern und höchstens ein Dezimalpunkt
  if (s === "" || !/^[-+]?(\d+\.?\d*|\.\d+)$/.test(s)) {
    return null;
  }
  const n = Number(s);
  return Number.isFinite(n) ? n : null;
};

export const inRange = (n: number, r: INumberRule): boolean => {
  if (!Number.isFinite(n)) {
    return false;
  }
  if (r.integer && !Number.isInteger(n)) {
    return false;
  }
  if (r.min != null && (r.minExclusive ? n <= r.min : n < r.min)) {
    return false;
  }
  if (r.max != null && n > r.max) {
    return false;
  }
  return true;
};

// Text -> gültige Zahl im Bereich, sonst null
export const parseNumber = (input: unknown, r: INumberRule = {}): number | null => {
  const n = parseDecimal(input);
  if (n == null || !inRange(n, r)) {
    return null;
  }
  return n;
};

// Sollwert: (0, max] mit max 110 °C bzw. 230 °F; 0 und leer sind ungültig
export const maxTargetFor = (fahrenheit: boolean) => (fahrenheit ? 230 : 110);
export const parseTargetTemp = (input: unknown, fahrenheit: boolean): number | null => {
  const n = parseNumber(input, { min: 0, minExclusive: true, max: maxTargetFor(fahrenheit) });
  return n == null ? null : Math.round(n * 10) / 10;
};

// Zahl für ein Eingabefeld formatieren (ohne überflüssige Nachkommastellen)
export const formatNumberInput = (n: number | null | undefined, decimals = 2): string => {
  if (n == null || !Number.isFinite(n)) {
    return "";
  }
  const f = 10 ** decimals;
  return String(Math.round(n * f) / f);
};
