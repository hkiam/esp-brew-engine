/*
 * Fehlertexte der API übersetzen: die Engine liefert "code" (docs/API.md) und eine englische
 * "message" für Logs. Angezeigt wird der übersetzte Code; die message nur als Ergänzung, wenn sie
 * Details enthält (z. B. Pin-Konflikte bei INVALID), oder als Rückfall für unbekannte Codes.
 */
import type { IApiResult } from "@/interfaces/IApiResult";

type TFn = (key: string, named?: Record<string, unknown>) => string;
type TeFn = (key: string) => boolean;

// Codes, deren message wertvolle Details enthält (Liste der Konflikte, Bereich …)
const DETAIL_CODES = new Set(["INVALID", "OUT_OF_RANGE", "CONFIG_FAULT", "NVS_ERROR", "HTTP", "LIMIT", "NO_SENSOR", "NO_HEATER", "RUNNING", "PUMP_CONFLICT"]);

export const apiErrorText = (t: TFn, te: TeFn, r: Pick<IApiResult, "code" | "message"> | null | undefined, fallbackKey = "general.command_failed"): string => {
  const code = r?.code;
  const message = (r?.message ?? "").trim();
  if (code && te(`errors.${code}`)) {
    if (code === "PIN_LOCKED") {
      const m = /(\d+)/.exec(message);
      return t("errors.PIN_LOCKED", { s: m ? m[1] : "60" });
    }
    const base = t(`errors.${code}`);
    return DETAIL_CODES.has(code) && message ? `${base}: ${message}` : base;
  }
  if (message) {
    return `${t(fallbackKey)}: ${message}`;
  }
  return t(fallbackKey);
};
