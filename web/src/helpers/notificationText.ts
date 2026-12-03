/*
 * Hinweise (Notifications) eines Plans verständlich machen und prüfen.
 *
 * Bezug (siehe docs/API.md):
 *  - ref "start":     timeFromStart min nach Programmstart
 *  - ref "stepStart": timeFromStart min nach Beginn der Haltezeit der Rast stepIndex
 *  - ref "stepEnd":   timeFromStart min VOR Ende der Haltezeit der Rast stepIndex
 * stepIndex ist IMashStep.index. Die Zeiten hier sind Planwerte (ohne Überzeit beim Aufheizen),
 * sie dienen nur der Sortierung und Warnungen, nicht der Ablaufsteuerung.
 */
import type { IMashStep } from "@/interfaces/IMashStep";
import type { INotification } from "@/interfaces/INotification";

type TFn = (key: string, named?: Record<string, unknown>) => string;

export const sortSteps = (steps: Array<IMashStep>): Array<IMashStep> => [...steps].sort((a, b) => a.index - b.index);

export const findStep = (steps: Array<IMashStep>, index: number): IMashStep | null => steps.find((s) => s.index === index) ?? null;

// geplante Gesamtdauer: Summe aus Aufheiz- und Rastzeit aller Rasten
export const scheduleMinutes = (steps: Array<IMashStep>): number => steps.reduce((sum, s) => sum + (Number(s.stepTime) || 0) + (Number(s.time) || 0), 0);

// Kochrast: letzte Rast mit der höchsten Temperatur (bei leerem Plan null)
export const boilStepOf = (steps: Array<IMashStep>): IMashStep | null => {
  let best: IMashStep | null = null;
  for (const s of sortSteps(steps)) {
    if (best == null || s.temperature >= best.temperature) {
      best = s;
    }
  }
  return best;
};

// geplanter Beginn und Ende der Haltezeit einer Rast (min ab Programmstart)
const holdWindow = (steps: Array<IMashStep>, index: number): { start: number; end: number } | null => {
  let t = 0;
  for (const s of sortSteps(steps)) {
    const start = t + (Number(s.stepTime) || 0);
    const end = start + (Number(s.time) || 0);
    if (s.index === index) {
      return { start, end };
    }
    t = end;
  }
  return null;
};

// geplanter Zeitpunkt ab Programmstart; null, wenn die Rast nicht existiert
export const plannedMinute = (n: INotification, steps: Array<IMashStep>): number | null => {
  if (n.ref === "stepStart" || n.ref === "stepEnd") {
    const w = holdWindow(steps, n.stepIndex);
    if (w == null) {
      return null;
    }
    return n.ref === "stepStart" ? w.start + n.timeFromStart : w.end - n.timeFromStart;
  }
  return n.timeFromStart;
};

const REF_ORDER: Record<string, number> = { start: 0, stepStart: 1, stepEnd: 2 };

// chronologisch nach geplantem Zeitpunkt; Hinweise auf fehlende Rasten ans Ende
export const compareNotifications =
  (steps: Array<IMashStep>) =>
  (a: INotification, b: INotification): number => {
    const ma = plannedMinute(a, steps);
    const mb = plannedMinute(b, steps);
    if (ma == null || mb == null) {
      if (ma == null && mb == null) {
        return a.stepIndex - b.stepIndex || a.timeFromStart - b.timeFromStart;
      }
      return ma == null ? 1 : -1;
    }
    return ma - mb || (REF_ORDER[a.ref] ?? 0) - (REF_ORDER[b.ref] ?? 0) || a.name.localeCompare(b.name);
  };

const stepLabel = (t: TFn, steps: Array<IMashStep>, index: number): string => {
  const step = findStep(steps, index);
  return step != null ? step.name : t("notificationEditor.missing_step_label", { index });
};

// Klartext, z. B. „15 min nach Beginn der Rast ‚Kochen‘“
export const describeNotificationTime = (t: TFn, n: INotification, steps: Array<IMashStep>): string => {
  const min = n.timeFromStart;
  if (n.ref === "stepStart") {
    const step = stepLabel(t, steps, n.stepIndex);
    return min === 0 ? t("notificationEditor.desc_step_start_0", { step }) : t("notificationEditor.desc_step_start", { min, step });
  }
  if (n.ref === "stepEnd") {
    const step = stepLabel(t, steps, n.stepIndex);
    return min === 0 ? t("notificationEditor.desc_step_end_0", { step }) : t("notificationEditor.desc_step_end", { min, step });
  }
  return min === 0 ? t("notificationEditor.desc_start_0") : t("notificationEditor.desc_start", { min });
};

// Warnungen zu einem Hinweis (leere Liste = in Ordnung)
export const notificationWarnings = (t: TFn, n: INotification, steps: Array<IMashStep>): Array<string> => {
  const warnings: Array<string> = [];
  if (n.ref === "stepStart" || n.ref === "stepEnd") {
    const step = findStep(steps, n.stepIndex);
    if (step == null) {
      warnings.push(t("notificationEditor.warn_missing_step"));
    } else if (n.timeFromStart > step.time) {
      warnings.push(t("notificationEditor.warn_beyond_step", { min: n.timeFromStart, hold: step.time, step: step.name }));
    }
  } else if (steps.length > 0) {
    const total = scheduleMinutes(steps);
    if (n.timeFromStart > total) {
      warnings.push(t("notificationEditor.warn_beyond_end", { min: n.timeFromStart, total }));
    }
  }
  return warnings;
};

// Plan zum Senden vorbereiten: Rasten-Indizes dicht 0..n-1 in Anzeige-Reihenfolge, Hinweise mit
// Rastbezug werden mit umgestellt (so stimmen Index und Position überein), strikeTemp nur mit waitForConfirm
export const compactSchedule = (steps: Array<IMashStep>, notifications: Array<INotification>): { steps: Array<IMashStep>; notifications: Array<INotification> } => {
  const map: Record<number, number> = {};
  const compacted = sortSteps(steps).map((s, i) => {
    map[s.index] = i;
    return { ...JSON.parse(JSON.stringify(s)), index: i, strikeTemp: s.waitForConfirm ? s.strikeTemp : 0 } as IMashStep;
  });
  const remapped = notifications.map((n) => ({ ...JSON.parse(JSON.stringify(n)), stepIndex: n.ref === "stepStart" || n.ref === "stepEnd" ? (map[n.stepIndex] ?? n.stepIndex) : 0 }) as INotification);
  return { steps: compacted, notifications: remapped };
};

// erster Hinweis, dessen Rast nicht (mehr) existiert (würde nie ausgelöst)
export const findOrphanNotification = (steps: Array<IMashStep>, notifications: Array<INotification>): INotification | null => notifications.find((n) => (n.ref === "stepStart" || n.ref === "stepEnd") && findStep(steps, n.stepIndex) == null) ?? null;

// Indizes nach Verschieben/Ändern einer Rast auf die Hinweise übertragen
export const remapNotifications = (notifications: Array<INotification>, map: Record<number, number>): Array<INotification> => notifications.map((n) => (n.ref !== "start" && map[n.stepIndex] != null ? { ...n, stepIndex: map[n.stepIndex] } : n));
