// Bezug eines Hinweises: Programmstart, Beginn der Haltezeit einer Rast, Ende der Haltezeit einer Rast
export type NotificationRef = "start" | "stepStart" | "stepEnd";

export interface INotification {
  name: string;
  message: string;
  // ref=start: min nach Programmstart; ref=stepStart: min nach Beginn der Haltezeit;
  // ref=stepEnd: min VOR Ende der Haltezeit der Rast stepIndex
  timeFromStart: number;
  // nur im laufenden Plan (GetRunningSchedule): berechneter Zeitpunkt (Unix-Sekunden der Steuerung)
  timePoint?: number;
  buzzer: boolean;
  ref: NotificationRef;
  // Index der Rast (IMashStep.index) für ref=stepStart/stepEnd
  stepIndex: number;
  done?: boolean;
}

export const defaultNotification: INotification = {
  name: "New Notification",
  message: "",
  timeFromStart: 0,
  buzzer: true,
  ref: "start",
  stepIndex: 0,
  done: false,
};

export const normalizeNotification = (n: Partial<INotification>): INotification => ({
  ...defaultNotification,
  ...n,
  ref: n.ref === "stepStart" || n.ref === "stepEnd" ? n.ref : "start",
  stepIndex: typeof n.stepIndex === "number" && Number.isFinite(n.stepIndex) ? n.stepIndex : 0,
});
