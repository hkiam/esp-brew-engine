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
  // wird aufgerufen, wenn die Meldung ohne Knopfdruck abläuft oder ersetzt wird
  onExpire?: () => void;
}

export const currentToast = ref<IToast | null>(null);
let seq = 0;

export const toast = (text: string, color = "success", opts: Partial<Omit<IToast, "id" | "text" | "color">> = {}) => {
  const prev = currentToast.value;
  seq += 1;
  currentToast.value = { id: seq, text, color, timeout: opts.timeout ?? (color === "error" ? 8000 : 3500), ...opts };
  // ersetzte Meldung mit ausstehender Aktion: Ablauf auslösen (z. B. verzögertes Aufheben senden)
  prev?.onExpire?.();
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
