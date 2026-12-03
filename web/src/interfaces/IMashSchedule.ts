import type { IMashStep } from "./IMashStep";
import type { INotification } from "./INotification";

export interface IMashSchedule {
  name: string;
  boil: boolean;
  temporary: boolean;
  // optional: Plan, der nach Programmende zum Start angeboten wird (z. B. Kochplan nach dem Maischen)
  nextSchedule?: string | null;
  steps: Array<IMashStep>;
  notifications: Array<INotification>;
}
