/*
 * Globale Kurzmeldung (Snackbar im Layout), damit Meldungen auch nach einem Seitenwechsel sichtbar
 * bleiben und globale Dialoge (Hinweise, Störung, Wiederaufnahme) dieselbe Anzeige nutzen.
 */
import { ref } from "vue";

export interface IToast {
  id: number;
  text: string;
  color: string;
  timeout: number;
  // optionaler Knopf (z. B. "Rückgängig")
  actionText?: string;
  action?: () => void;
  /*
   * wird aufgerufen, wenn die Meldung ohne Knopfdruck abläuft (geschlossen wird). NICHT beim
   * Ersetzen durch eine neue Meldung: verzögerte Aktionen (z. B. Aufheben einer Übersteuerung) laufen
   * über eigene Zeitgeber des Aufrufers, damit eine neue Meldung sie weder vorzeitig auslöst noch
   * verschluckt.
   */
  onExpire?: () => void;
}

export const currentToast = ref<IToast | null>(null);
let seq = 0;

export const toast = (text: string, color = "success", opts: Partial<Omit<IToast, "id" | "text" | "color">> = {}) => {
  seq += 1;
  // die ersetzte Meldung löst bewusst nichts aus (siehe onExpire)
  currentToast.value = { id: seq, text, color, timeout: opts.timeout ?? (color === "error" ? 8000 : 3500), ...opts };
};

export const closeToast = (id: number, viaAction: boolean) => {
  const c = currentToast.value;
  if (c == null || c.id !== id) {
    return;
  }
  currentToast.value = null;
  if (viaAction) {
    c.action?.();
  } else {
    c.onExpire?.();
  }
};
