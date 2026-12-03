/* eslint-disable import/prefer-default-export */
/*
 * Live-Zustand der Brausteuerung (Polling der "Data"-Schnittstelle).
 *
 * Das Polling läuft global: die Kopfzeile zeigt auf jeder Seite Temperatur/Status, und fällige
 * Hinweise erscheinen auch, wenn man gerade in den Einstellungen ist.
 *
 * Hinweise werden NICHT mehr im Browser erraten (früher: Wechsel von nextNotification). Die Engine
 * führt eine Ereignisliste (events[], notifySeq) und merkt sich, bis wohin quittiert ist
 * (notifyAckSeq). Offen ist jedes Ereignis mit seq > notifyAckSeq, das nicht acked ist – so sehen
 * alle Geräte dieselbe Warteschlange, und verpasste Hinweise gehen nicht verloren.
 */
import BoostStatus from "@/enums/BoostStatus";
import type WebConn from "@/helpers/webConn";
import { onUncertainResult } from "@/helpers/webConn";
import type { IDataPacket } from "@/interfaces/IDataPacket";
import type { IExecutionStep } from "@/interfaces/IExecutionStep";
import type { INotification } from "@/interfaces/INotification";
import type { ITempSensor } from "@/interfaces/ITempSensor";
import { defineStore } from "pinia";
import { computed, ref } from "vue";

export type StepPhase = "ramp" | "hold" | "confirm";
export interface ICurrentStep {
  index: number;
  count: number;
  name: string;
  hold: boolean;
  phase?: StepPhase;
  target: number;
  endTime: number;
  programEndTime: number;
}
export interface INextNotification {
  name: string;
  message: string;
  time: number;
}
export interface IBleStatus {
  enabled: boolean;
  connections: number;
  sessionActive: boolean;
  interactionCode: number;
  phase: string;
}
export interface ISensorReading {
  sensor: string;
  temp: number;
}
export type BrewEventKind = "notification" | "confirm" | "finished" | "fault";
export interface IBrewEvent {
  seq: number;
  kind: BrewEventKind;
  name: string;
  message: string;
  time: number;
  acked: boolean;
}
export interface IAwaitingConfirm {
  seq: number;
  name: string;
  message: string;
  kind: string;
  since: number;
}
export interface IResumeInfo {
  schedule: string | null;
  stepIndex: number;
  stepName: string;
  // null: der Lauf heizte noch auf, die Rast beginnt erst nach dem Aufheizen
  remainingSeconds: number | null;
  savedAt: number;
  manualTarget: number | null;
  // neuere Firmware: wird beim Fortsetzen wiederhergestellt (fehlt bei älterer Firmware)
  paused?: boolean;
  overrideTarget?: number | null;
}

// Daten gelten als veraltet, wenn so lange kein Data-Paket mehr kam
export const STALE_AFTER_MS = 6000;
// höchstens so viele Verlaufspunkte im Speicher
const MAX_LOG_POINTS = 3000;
// höchstens so viele Nachlade-Stücke je Poll (Schutz gegen Endlosschleife)
const MAX_LOG_CHUNKS = 25;

export const useLiveStore = defineStore("live", () => {
  let webConn: WebConn | null = null;

  const loaded = ref(false);
  const status = ref<string>("");
  const stirStatus = ref<string>("");
  const temperature = ref<number | null>(null);
  const tempUnit = ref<"C" | "F" | null>(null);
  const outputPercent = ref<number | null>(null);
  const targetTemperature = ref<number | null>(null);
  const manualOverrideTemperature = ref<number | null>(null);
  const manualOverrideOutput = ref<number | null>(null);
  const inOverTime = ref(false);
  const boostStatus = ref<BoostStatus>(BoostStatus.Off);
  const sensorFault = ref(false);
  const fault = ref<string | null>(null);
  const faultCode = ref<string | null>(null);
  const faultAcked = ref(true);
  const configFault = ref<string | null>(null);
  const heatWaitPump = ref(false);
  const paused = ref(false);
  const running = ref(false);
  // App-Session ohne laufende Regelung (z. B. geplanter verzögerter Heizstart der App): Stop anbieten
  const appSession = ref(false);
  const appDelayedStart = ref(false);
  const runningSchedule = ref<string | null>(null);
  // zuletzt gelaufener Plan (für "Programm beendet" → Folgeplan anbieten)
  const lastScheduleName = ref<string | null>(null);
  const currentStep = ref<ICurrentStep | null>(null);
  const nextNotification = ref<INextNotification | null>(null);
  const ble = ref<IBleStatus | null>(null);
  const boilTemp = ref<number | null>(null);
  const sensorReadings = ref<Array<ISensorReading>>([]);
  const tempSensors = ref<Array<ITempSensor>>([]);
  const uptime = ref<number | null>(null);
  const serverTime = ref<number | null>(null);
  const resetReason = ref<string | null>(null);
  const notifySeq = ref(0);
  const notifyAckSeq = ref(0);
  const events = ref<Array<IBrewEvent>>([]);
  const awaitingConfirm = ref<IAwaitingConfirm | null>(null);
  const resume = ref<IResumeInfo | null>(null);
  const expectedRateKPerMin = ref<number | null>(null);
  const pinRequired = ref(false);
  const defaultApPassword = ref(false);
  const appHeatAllowed = ref(false);
  const runningVersion = ref<number | null>(null);

  const executionSteps = ref<Array<IExecutionStep>>([]);
  const notifications = ref<Array<INotification>>([]);

  // Temperaturverlauf (die Engine loggt nur Änderungen)
  const tempLog = ref<Array<IDataPacket>>([]);
  // erhöht sich bei jeder Änderung des Verlaufs (billiger Auslöser für das Diagramm)
  const tempLogVersion = ref(0);
  let lastLogDate: number | null = null;
  // erhöht sich bei jedem resetLog: Antworten auf Anfragen mit altem lastDate werden verworfen
  let logGeneration = 0;
  let lastRunningVersion = -1;

  // Uhrabgleich: Restzeiten mit der Uhr des ESP rechnen
  const serverOffsetMs = ref(0);
  const nowTick = ref(Date.now());
  // Zeitpunkt (Browseruhr) des letzten erfolgreichen Data-Pakets
  const lastDataAt = ref<number | null>(null);
  const stale = computed(() => lastDataAt.value == null || nowTick.value - lastDataAt.value > STALE_AFTER_MS);
  // Countdown-Uhr: steht bei veralteten Daten auf dem Stand des letzten Pakets (Countdowns angehalten)
  const serverNow = computed(() => (stale.value && lastDataAt.value != null ? lastDataAt.value : nowTick.value) + serverOffsetMs.value);

  const fetchRunningSchedule = async () => {
    if (webConn == null) {
      return;
    }
    const r = await webConn.doPostRequest({ command: "GetRunningSchedule", data: null });
    if (r.success && r.data) {
      executionSteps.value = Array.isArray(r.data.steps) ? r.data.steps : [];
      notifications.value = Array.isArray(r.data.notifications) ? r.data.notifications : [];
      lastRunningVersion = typeof r.data.version === "number" ? r.data.version : lastRunningVersion;
    }
  };

  const fetchSensors = async () => {
    if (webConn == null) {
      return;
    }
    const r = await webConn.doPostRequest({ command: "GetTempSettings", data: null });
    if (r.success && Array.isArray(r.data)) {
      tempSensors.value = r.data;
    }
  };

  /*
   * Verlauf ergänzen: die Engine liefert Punkte aufsteigend und nur neuere als lastDate. Normalfall
   * ist also Anhängen; nur bei Überlappung (z. B. Uhr der Steuerung gestellt) wird zusammengeführt
   * und sortiert.
   */
  const mergeTempLog = (incoming: Array<IDataPacket>) => {
    const valid = incoming.filter((p) => p != null && Number.isFinite(p.time) && Number.isFinite(p.temp));
    if (valid.length === 0) {
      return;
    }
    const log = tempLog.value;
    const lastTime = log.length ? log[log.length - 1].time : Number.NEGATIVE_INFINITY;
    let ascending = true;
    for (let i = 1; i < valid.length; i++) {
      if (valid[i].time <= valid[i - 1].time) {
        ascending = false;
        break;
      }
    }
    let next: Array<IDataPacket>;
    if (ascending && valid[0].time > lastTime) {
      next = log.concat(valid);
    } else {
      const byTime = new Map<number, number>();
      log.forEach((p) => byTime.set(p.time, p.temp));
      valid.forEach((p) => byTime.set(p.time, p.temp));
      next = [...byTime.entries()].map(([time, temp]) => ({ time, temp })).sort((a, b) => a.time - b.time);
    }
    tempLog.value = next.length > MAX_LOG_POINTS ? next.slice(-MAX_LOG_POINTS) : next;
    tempLogVersion.value += 1;
  };

  const applyLogChunk = (d: any) => {
    const chunk: Array<IDataPacket> = Array.isArray(d.tempLog) ? d.tempLog : [];
    mergeTempLog(chunk);
    if (chunk.length > 0) {
      const last = chunk[chunk.length - 1].time;
      if (Number.isFinite(last) && (lastLogDate == null || last > lastLogDate)) {
        lastLogDate = last;
      }
    }
    return chunk.length;
  };

  const num = (v: unknown): number | null => (typeof v === "number" && Number.isFinite(v) ? v : null);

  const refresh = async (): Promise<boolean> => {
    if (webConn == null) {
      return false;
    }
    const genAtRequest = logGeneration;
    const r = await webConn.doPostRequest({ command: "Data", data: { lastDate: lastLogDate } });
    if (!r.success || r.data == null || typeof r.data !== "object") {
      return false;
    }
    const d = r.data;
    lastDataAt.value = Date.now();
    nowTick.value = lastDataAt.value;

    /*
     * Neustart der Steuerung (uptime kleiner als zuvor) oder Uhr der Steuerung zurückgestellt
     * (serverTime springt rückwärts): der gemerkte lastDate passt nicht mehr zum Log der Engine ->
     * Verlauf komplett neu laden. Toleranz 5 s gegen Rundung/Jitter der Uhr.
     */
    const newUptime = num(d.uptime);
    const newServerTime = num(d.serverTime);
    if ((newUptime != null && uptime.value != null && newUptime < uptime.value) || (newServerTime != null && serverTime.value != null && newServerTime < serverTime.value - 5)) {
      resetLog();
    }

    if (typeof d.serverTime === "number") {
      serverOffsetMs.value = d.serverTime * 1000 - Date.now();
      serverTime.value = d.serverTime;
    }

    const wasRunning = running.value;
    status.value = d.status ?? "";
    stirStatus.value = d.stirStatus ?? "";
    tempUnit.value = d.tempUnit === "F" ? "F" : d.tempUnit === "C" ? "C" : null;
    temperature.value = d.sensorFault === true ? null : num(d.temp);
    outputPercent.value = num(d.output);
    manualOverrideOutput.value = num(d.manualOverrideOutput);
    manualOverrideTemperature.value = num(d.manualOverrideTargetTemp);
    targetTemperature.value = num(d.targetTemp);
    inOverTime.value = d.inOverTime === true;
    boostStatus.value = d.boostStatus ?? BoostStatus.Off;
    sensorFault.value = d.sensorFault === true;
    fault.value = d.fault ?? null;
    faultCode.value = d.faultCode ?? null;
    // ältere Firmware ohne faultAcked: Störung gilt als offen, solange fault gesetzt ist
    faultAcked.value = typeof d.faultAcked === "boolean" ? d.faultAcked : d.fault == null;
    configFault.value = d.configFault ?? null;
    heatWaitPump.value = d.heatWaitPump === true;
    paused.value = d.paused === true;
    running.value = d.running === true;
    appSession.value = d.appSession === true;
    appDelayedStart.value = d.appDelayedStart === true;
    runningSchedule.value = d.schedule ?? null;
    if (running.value) {
      lastScheduleName.value = runningSchedule.value;
    }
    currentStep.value = d.currentStep ?? null;
    nextNotification.value = d.nextNotification ?? null;
    ble.value = d.ble ?? null;
    boilTemp.value = num(d.boilTemp);
    sensorReadings.value = Array.isArray(d.temps) ? d.temps : [];
    uptime.value = num(d.uptime);
    resetReason.value = typeof d.resetReason === "string" ? d.resetReason : null;
    notifySeq.value = num(d.notifySeq) ?? 0;
    notifyAckSeq.value = num(d.notifyAckSeq) ?? 0;
    events.value = Array.isArray(d.events) ? [...d.events].sort((a: IBrewEvent, b: IBrewEvent) => a.seq - b.seq) : [];
    awaitingConfirm.value = d.awaitingConfirm ?? null;
    resume.value = d.resume ?? null;
    expectedRateKPerMin.value = num(d.expectedRateKPerMin);
    pinRequired.value = d.pinRequired === true;
    defaultApPassword.value = d.defaultApPassword === true;
    appHeatAllowed.value = d.appHeatAllowed === true;
    runningVersion.value = num(d.runningVersion);

    // neuer Lauf: Verlauf neu laden (lastDate zurücksetzen). Die Engine hält ihr Log bis zu 6 h; ein
    // anderswo gestarteter Lauf wird so mit vollständigem Verlauf angezeigt.
    if (running.value && !wasRunning && loaded.value) {
      resetLog();
    }

    // Verlauf: gestückelt nachladen, solange die Engine weitere Punkte meldet
    // Wurde der Verlauf seit dem Absenden zurückgesetzt (Neustart, neuer Lauf, Start), passt das Stück
    // nicht zum neuen Stand (es enthält nur Punkte nach dem alten lastDate): verwerfen und von vorn laden.
    let complete = true;
    if (genAtRequest === logGeneration) {
      applyLogChunk(d);
      complete = d.logComplete !== false;
    } else {
      complete = false;
    }
    for (let i = 0; !complete && i < MAX_LOG_CHUNKS; i++) {
      const gen = logGeneration;
      const more = await webConn.doPostRequest({ command: "Data", data: { lastDate: lastLogDate } });
      if (!more.success || more.data == null || typeof more.data !== "object") {
        break;
      }
      if (gen !== logGeneration) {
        continue;
      }
      if (applyLogChunk(more.data) === 0) {
        break;
      }
      complete = more.data.logComplete !== false;
    }

    if (running.value && runningVersion.value != null && lastRunningVersion !== runningVersion.value) {
      await fetchRunningSchedule();
    } else if (running.value && runningVersion.value == null && executionSteps.value.length === 0 && lastRunningVersion === -1) {
      // ältere Firmware ohne runningVersion: einmal je Lauf laden
      await fetchRunningSchedule();
    }
    if (!running.value && wasRunning) {
      executionSteps.value = [];
      notifications.value = [];
      lastRunningVersion = -1;
    }
    if (tempSensors.value.length === 0 && (sensorReadings.value.length > 0 || !loaded.value)) {
      fetchSensors();
    }
    loaded.value = true;
    return true;
  };

  // Polling: immer nur eine Anfrage gleichzeitig, bei Fehlern langsamer, im Hintergrund seltener
  let pollTimer: number | null = null;
  let tickTimer: number | null = null;
  let failures = 0;
  let started = false;
  let polling = false;
  let pollAgain = false;

  const poll = async () => {
    if (polling) {
      // läuft schon: danach sofort noch einmal (z. B. pollNow nach einem Befehl)
      pollAgain = true;
      return;
    }
    polling = true;
    pollTimer = null;
    let ok = false;
    try {
      ok = await refresh();
    } catch {
      ok = false;
    } finally {
      polling = false;
    }
    failures = ok ? 0 : failures + 1;
    let delay = document.hidden ? 10000 : 2000;
    if (failures > 0) {
      delay = Math.min(15000, 2000 * 2 ** Math.min(failures - 1, 3));
    }
    if (pollAgain) {
      pollAgain = false;
      delay = 0;
    }
    if (pollTimer == null) {
      pollTimer = window.setTimeout(poll, delay);
    }
  };

  const pollNow = () => {
    if (pollTimer != null) {
      window.clearTimeout(pollTimer);
      pollTimer = null;
    }
    poll();
  };

  const start = (conn: WebConn) => {
    if (started) {
      return;
    }
    started = true;
    webConn = conn;
    // nach unklarem Befehlsergebnis (Timeout trotz Wiederholung) sofort den Zustand holen
    onUncertainResult(() => pollNow());
    document.addEventListener("visibilitychange", () => {
      if (!document.hidden) {
        pollNow();
      }
    });
    tickTimer = window.setInterval(() => {
      nowTick.value = Date.now();
    }, 1000);
    poll();
  };

  const stop = () => {
    if (pollTimer != null) {
      window.clearTimeout(pollTimer);
    }
    if (tickTimer != null) {
      window.clearInterval(tickTimer);
    }
    started = false;
  };

  const resetLog = () => {
    tempLog.value = [];
    tempLogVersion.value += 1;
    lastLogDate = null;
    logGeneration += 1;
  };

  // ---------------------------------------------------------------- abgeleitete Werte
  const boiling = computed(() => boilTemp.value != null && targetTemperature.value != null && running.value && targetTemperature.value >= boilTemp.value - 0.05);

  const stepRemaining = computed(() => (currentStep.value == null ? null : currentStep.value.endTime - serverNow.value / 1000));

  // offene (unquittierte) Ereignisse, ältestes zuerst
  const pendingEvents = computed(() => events.value.filter((e) => e.seq > notifyAckSeq.value && !e.acked));

  // Störung offen (Start gesperrt, bis AckFault)
  const faultOpen = computed(() => (fault.value != null || faultCode.value != null) && !faultAcked.value);

  // Lauf wartet auf Bestätigung
  const waitingConfirm = computed(() => awaitingConfirm.value != null || currentStep.value?.phase === "confirm");

  // Zustand für Farben/Badges: Störung > Fühler > Bestätigung > Pause > Lauf > Leerlauf
  const tone = computed<"error" | "warning" | "info" | "success" | "idle">(() => {
    if (faultOpen.value || status.value === "Fault" || status.value === "Overtemperature") {
      return "error";
    }
    if (sensorFault.value) {
      return running.value ? "error" : "warning";
    }
    if (configFault.value) {
      return "warning";
    }
    if (waitingConfirm.value && running.value) {
      return "warning";
    }
    if (status.value === "Resumable") {
      return "warning";
    }
    if (paused.value) {
      return "info";
    }
    if (running.value) {
      return "success";
    }
    return "idle";
  });

  return {
    loaded,
    status,
    stirStatus,
    temperature,
    tempUnit,
    outputPercent,
    targetTemperature,
    manualOverrideTemperature,
    manualOverrideOutput,
    inOverTime,
    boostStatus,
    sensorFault,
    fault,
    faultCode,
    faultAcked,
    configFault,
    heatWaitPump,
    paused,
    running,
    appSession,
    appDelayedStart,
    runningSchedule,
    lastScheduleName,
    currentStep,
    nextNotification,
    ble,
    boilTemp,
    sensorReadings,
    tempSensors,
    uptime,
    serverTime,
    resetReason,
    notifySeq,
    notifyAckSeq,
    events,
    awaitingConfirm,
    resume,
    expectedRateKPerMin,
    pinRequired,
    defaultApPassword,
    appHeatAllowed,
    runningVersion,
    executionSteps,
    notifications,
    tempLog,
    tempLogVersion,
    serverOffsetMs,
    serverNow,
    nowTick,
    lastDataAt,
    stale,
    boiling,
    stepRemaining,
    pendingEvents,
    faultOpen,
    waitingConfirm,
    tone,
    start,
    stop,
    pollNow,
    resetLog,
    fetchSensors,
    fetchRunningSchedule,
  };
});
