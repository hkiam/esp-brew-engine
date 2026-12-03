// Wrapper function for webrequests so we can change the used class or total backend logic
import type { IApiResult } from "@/interfaces/IApiResult";
import { ref } from "vue";

// Verbindungszustand für die ganze Oberfläche (Banner im Layout)
export const connectionOk = ref<boolean>(true);
export const lastContact = ref<number | null>(null);

export default class WebConn {
  public rootUrl: string | null = null;

  constructor(rootUrl: string) {
    this.rootUrl = rootUrl;
  }

  // Liefert immer ein Ergebnis (nie reject): Netzwerkfehler, Timeout und HTTP-Fehler werden zu
  // success=false mit Meldung. Früher: kein Timeout (hängende Anfragen stapelten sich alle 3 s),
  // HTTP-Fehler wurden als JSON geparst, Netzwerkfehler als unbehandelte Promise-Rejection.
  async doPostRequest(data: any, timeoutMs = 8000): Promise<IApiResult> {
    const url = `${this.rootUrl}api`;
    const controller = new AbortController();
    const timer = window.setTimeout(() => controller.abort(), timeoutMs);

    try {
      const result = await fetch(url, {
        method: "POST",
        mode: "cors",
        cache: "no-cache",
        credentials: "omit",
        headers: {
          "Content-Type": "application/json",
        },
        body: JSON.stringify(data),
        signal: controller.signal,
      });

      if (!result.ok) {
        // HTTP-Fehler (z. B. 431 Header zu lang, 403, 500): die Oberfläche bekommt keine Daten ->
        // wie ein Verbindungsproblem behandeln, sonst sähe der Nutzer veraltete Werte als aktuell
        connectionOk.value = false;
        const text = await result.text().catch(() => "");
        return { success: false, data: null, message: text || `HTTP ${result.status}` };
      }
      const json = (await result.json()) as IApiResult;
      connectionOk.value = true;
      lastContact.value = Date.now();
      return json;
    } catch (error: any) {
      connectionOk.value = false;
      const message = error?.name === "AbortError" ? "Timeout" : String(error?.message ?? error);
      return { success: false, data: null, message };
    } finally {
      window.clearTimeout(timer);
    }
  }
}
