export interface IApiResult {
  success: boolean;
  data: any;
  message: string;
  // Fehlercode der Engine (siehe docs/API.md), wird über i18n "errors.<CODE>" übersetzt.
  // Zusätzlich clientseitig: "UNCERTAIN" (Ergebnis unklar nach Zeitüberschreitung), "NETWORK", "HTTP".
  code?: string;
}
