import type { IMashStep } from "./IMashStep";
import type { INotification } from "./INotification";

// Eintrag der Liste „nicht übernommen / angepasst“ beim Import
export type ImportNoteKind = "skipped" | "adjusted";

export interface IImportNote {
  kind: ImportNoteKind;
  // was (z. B. „Dry Hop: 50 g Citra“)
  item: string;
  // warum (übersetzter Grund)
  reason: string;
}

export interface IImportedBeer {
  name: string | null;

  mashSteps: Array<IMashStep>;
  mashNotifications: Array<INotification>;
  mashNotificationsGrouped: Array<INotification>;

  boilSteps: Array<IMashStep>;
  boilNotifications: Array<INotification>;
  boilNotificationsGrouped: Array<INotification>;

  // verworfene bzw. angepasste Rezeptbestandteile, vor dem Übernehmen anzeigen
  notes: Array<IImportNote>;
}
