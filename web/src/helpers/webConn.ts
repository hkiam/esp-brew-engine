// Wrapper function for webrequests so we can change the used class or total backend logic
import type { IApiResult } from "@/interfaces/IApiResult";
import { ref } from "vue";

// Verbindungszustand für die ganze Oberfläche (Banner im Layout)
export const connectionOk = ref<boolean>(true);
export const lastContact = ref<number | null>(null);

/*
 * Befehle, die nur lesen (docs/API.md, Abschnitt PIN). Alle anderen ändern etwas und bekommen eine
 * requestId: geht die Antwort über schwaches WLAN verloren, wird EINMAL mit derselben requestId
 * wiederholt; die Engine führt den Befehl dann nicht ein zweites Mal aus, sondern liefert die
 * gespeicherte Antwort.
 */
const READ_ONLY = new Set(["Data", "GetRunningSchedule", "GetMashSchedules", "GetPIDSettings", "GetTempSettings", "GetHeaterSettings", "GetSystemSettings", "GetWifiSettings", "GetStackInfo", "GetBrewLog"]);
// Befehle, die die Engine nie per PIN sperrt
const PIN_FREE = new Set([...READ_ONLY, "Stop"]);
// Befehle, die beim Timeout nicht wiederholt werden (lange Laufzeit bzw. Neustart; Ergebnis kommt ohnehin nicht zurück)
const NO_RETRY = new Set(["Reboot", "FactoryReset", "BootIntoRecovery", "ScanWifi", "DetectTempSensors"]);

export const isMutating = (command: string) => !READ_ONLY.has(command);

export const newRequestId = (): string => {
  try {
    if (typeof crypto !== "undefined" && typeof crypto.randomUUID === "function") {
      return crypto.randomUUID();
    }
  } catch {
    /* randomUUID nur in sicheren Kontexten (https/localhost) – im AP-Modus (http) nicht verfügbar */
  }
  const rnd = new Uint8Array(16);
  try {
    crypto.getRandomValues(rnd);
  } catch {
    for (let i = 0; i < rnd.length; i++) {
      rnd[i] = Math.floor(Math.random() * 256);
    }
  }
  return Array.from(rnd, (b) => b.toString(16).padStart(2, "0")).join("");
};

// ------------------------------------------------------------------ PIN
const PIN_KEY = "brewPin";
// zuletzt eingegebene/gespeicherte PIN dieser Sitzung (hat Vorrang vor dem Speicher)
let sessionPin: string | null = null;

export const getStoredPin = (): string | null => {
  try {
    return sessionStorage.getItem(PIN_KEY) ?? localStorage.getItem(PIN_KEY);
  } catch {
    return null;
  }
};
export const storePin = (pin: string, remember: boolean) => {
  sessionPin = pin;
  try {
    sessionStorage.setItem(PIN_KEY, pin);
    if (remember) {
      localStorage.setItem(PIN_KEY, pin);
    } else {
      localStorage.removeItem(PIN_KEY);
    }
  } catch {
    /* Speicher gesperrt (privater Modus): PIN gilt nur für diese Anfrage */
  }
};
export const clearStoredPin = () => {
  sessionPin = null;
  try {
    sessionStorage.removeItem(PIN_KEY);
    localStorage.removeItem(PIN_KEY);
  } catch {
    /* ignorieren */
  }
};

// Abfrage im Layout (View.vue): wird angezeigt, solange pinPrompt gesetzt ist
export interface IPinPrompt {
  // vorige Eingabe war falsch
  wrong: boolean;
  resolve: (pin: string | null) => void;
}
export const pinPrompt = ref<IPinPrompt | null>(null);
// gesperrt bis (Date.now()-Millisekunden), nach zu vielen falschen PINs
export const pinLockedUntil = ref<number>(0);

let pendingPin: Promise<string | null> | null = null;

const askPin = (wrong: boolean): Promise<string | null> => {
  if (pendingPin != null) {
    return pendingPin;
  }
  pendingPin = new Promise<string | null>((resolve) => {
    pinPrompt.value = {
      wrong,
      resolve: (pin) => {
        pinPrompt.value = null;
        pendingPin = null;
        if (pin != null) {
          sessionPin = pin;
        }
        resolve(pin);
      },
    };
  });
  return pendingPin;
};

// Sekunden aus der PIN_LOCKED-Meldung ("... try again in 42 s"), sonst 60 s laut Vertrag
const lockedSeconds = (message: string | undefined) => {
  const m = /(\d+)/.exec(message ?? "");
  const s = m ? Number(m[1]) : 60;
  return Number.isFinite(s) && s > 0 && s <= 3600 ? s : 60;
};

// ------------------------------------------------------------------ Rückruf "Status prüfen"
let uncertainHandler: (() => void) | null = null;
// live.ts meldet sich hier an, damit nach unklarem Ergebnis sofort neu gepollt wird
export const onUncertainResult = (fn: () => void) => {
  uncertainHandler = fn;
};

export default class WebConn {
  public rootUrl: string | null = null;

  constructor(rootUrl: string) {
    this.rootUrl = rootUrl;
  }

  // ein einzelner HTTP-Versuch; transport=true heißt: keine Antwort erhalten (Timeout/Netzwerk)
  private async attempt(body: any, timeoutMs: number): Promise<{ result: IApiResult; transport: boolean }> {
    const url = `${this.rootUrl}api`;
    const controller = new AbortController();
    const timer = window.setTimeout(() => controller.abort(), timeoutMs);
    const headers: Record<string, string> = { "Content-Type": "application/json" };
    const pin = sessionPin ?? getStoredPin();
    if (pin && !PIN_FREE.has(body?.command)) {
      headers["X-Brew-Pin"] = pin;
    }
    try {
      const response = await fetch(url, {
        method: "POST",
        mode: "cors",
        cache: "no-cache",
        credentials: "omit",
        headers,
        body: JSON.stringify(body),
        signal: controller.signal,
      });

      if (!response.ok) {
        // HTTP-Fehler (z. B. 431 Header zu lang, 403, 500): die Oberfläche bekommt keine Daten ->
        // wie ein Verbindungsproblem behandeln, sonst sähe der Nutzer veraltete Werte als aktuell.
        // Antwortet die Engine mit JSON (z. B. PIN_REQUIRED mit 401/403), dieses auswerten.
        const text = await response.text().catch(() => "");
        try {
          const json = JSON.parse(text) as IApiResult;
          if (json != null && typeof json === "object" && typeof json.success === "boolean") {
            connectionOk.value = true;
            lastContact.value = Date.now();
            return { result: json, transport: false };
          }
        } catch {
          /* kein JSON */
        }
        connectionOk.value = false;
        return { result: { success: false, data: null, message: text || `HTTP ${response.status}`, code: "HTTP" }, transport: false };
      }
      const json: unknown = await response.json();
      // Antwort ohne gültige Ergebnisstruktur (null, kein Objekt, kein success): wie ein
      // Übertragungsfehler behandeln (ändernde Befehle werden mit derselben requestId wiederholt)
      if (json == null || typeof json !== "object" || Array.isArray(json) || typeof (json as IApiResult).success !== "boolean") {
        connectionOk.value = false;
        return { result: { success: false, data: null, message: "Invalid response", code: "BAD_RESPONSE" }, transport: true };
      }
      connectionOk.value = true;
      lastContact.value = Date.now();
      return { result: json as IApiResult, transport: false };
    } catch (error: any) {
      connectionOk.value = false;
      const timeout = error?.name === "AbortError";
      const message = timeout ? "Timeout" : String(error?.message ?? error);
      return { result: { success: false, data: null, message, code: timeout ? "TIMEOUT" : "NETWORK" }, transport: true };
    } finally {
      window.clearTimeout(timer);
    }
  }

  /*
   * Liefert immer ein Ergebnis (nie reject): Netzwerkfehler, Timeout und HTTP-Fehler werden zu
   * success=false mit Meldung und code.
   *  - Ändernde Befehle: requestId, bei fehlender Antwort genau eine Wiederholung mit derselben Id;
   *    bleibt auch die aus, code "UNCERTAIN" und sofortiges Neu-Pollen (der Befehl kann ausgeführt sein).
   *  - PIN_REQUIRED: PIN abfragen (Dialog im Layout) und mit derselben requestId erneut senden.
   *    "Stop" wartet nie auf eine PIN.
   */
  async doPostRequest(data: any, timeoutMs = 8000): Promise<IApiResult> {
    const command: string = data?.command ?? "";
    const body = { ...data };
    const mutating = isMutating(command);
    if (mutating && !body.requestId) {
      body.requestId = newRequestId();
    }

    let pinAttempts = 0;
    for (;;) {
      let { result, transport } = await this.attempt(body, timeoutMs);
      if (transport && mutating && !NO_RETRY.has(command)) {
        // einmal mit derselben requestId wiederholen
        ({ result, transport } = await this.attempt(body, timeoutMs));
        if (transport) {
          uncertainHandler?.();
          return { success: false, data: null, message: result.message, code: "UNCERTAIN" };
        }
      }

      if (!result.success && result.code === "PIN_LOCKED") {
        pinLockedUntil.value = Date.now() + lockedSeconds(result.message) * 1000;
        return result;
      }
      if (!result.success && result.code === "PIN_REQUIRED" && command !== "Stop" && pinAttempts < 5) {
        const wrong = sessionPin != null || getStoredPin() != null;
        sessionPin = null;
        clearStoredPin();
        pinAttempts += 1;
        const pin = await askPin(wrong);
        if (pin == null) {
          return result;
        }
        // Die abgelehnte Anfrage wurde nicht ausgeführt. Neue requestId, weil die Engine die
        // PIN_REQUIRED-Antwort unter der alten Id gespeichert haben kann.
        if (mutating) {
          body.requestId = newRequestId();
        }
        continue;
      }
      return result;
    }
  }
}
