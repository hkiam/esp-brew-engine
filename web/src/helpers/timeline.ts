/*
 * Rasten des LAUFENDEN Plans aus den Ausführungsschritten der Engine (GetRunningSchedule) ableiten.
 *
 * Früher wurden Rastenliste und Fortschritt aus dem gespeicherten Plan berechnet. Der laufende Plan
 * weicht davon ab (Start ab Rast, Überzeit, Verlängerung, eingefügte Aufheizrampe, Plan inzwischen
 * geändert) – angezeigt wird jetzt, was die Engine tatsächlich abarbeitet.
 *
 * Ausführungsschritte sind Stützpunkte (Zeit, Solltemperatur), linear verbunden. Die Angaben eines
 * Punkts (mashStep, hold) beschreiben den Abschnitt, der an diesem Punkt ENDET (wie in der Firmware:
 * der Haltepunkt liegt am Ende der Haltezeit). Eine Rast beginnt also am letzten Punkt davor, ihre
 * Haltezeit beginnt am Punkt vor dem ersten hold-Punkt und endet am letzten Punkt der Rast.
 */
import type { IExecutionStep } from "@/interfaces/IExecutionStep";

export interface ITimelineStep {
  index: number; // mashStep
  name: string;
  temperature: number;
  start: number; // Unix-Sekunden
  holdStart: number;
  end: number;
  rampMinutes: number;
  holdMinutes: number;
}

export const buildRunningTimeline = (steps: Array<IExecutionStep>): Array<ITimelineStep> => {
  const all = steps.filter((s) => s != null && Number.isFinite(s.time)).sort((a, b) => a.time - b.time);
  const result: Array<ITimelineStep> = [];
  let i = 0;
  while (i < all.length) {
    const k = all[i].mashStep;
    if (typeof k !== "number" || k < 0) {
      i += 1;
      continue;
    }
    // zusammenhängende Punkte derselben Rast
    let j = i;
    while (j + 1 < all.length && all[j + 1].mashStep === k) {
      j += 1;
    }
    const start = i > 0 ? all[i - 1].time : all[i].time;
    const end = all[j].time;
    let holdIdx = -1;
    for (let x = i; x <= j; x++) {
      if (all[x].hold === true) {
        holdIdx = x;
        break;
      }
    }
    const holdStart = holdIdx < 0 ? end : holdIdx > 0 ? Math.max(start, all[holdIdx - 1].time) : start;
    const named = all.slice(i, j + 1).find((p) => p.name) ?? all[i];
    const target = holdIdx >= 0 ? all[holdIdx].temperature : all[j].temperature;
    result.push({
      index: k,
      name: named.name ?? "",
      temperature: target,
      start,
      holdStart,
      end,
      rampMinutes: Math.max(0, Math.round((holdStart - start) / 60)),
      holdMinutes: Math.max(0, Math.round((end - holdStart) / 60)),
    });
    i = j + 1;
  }
  return result;
};
