/* eslint-disable import/prefer-default-export */
/*
 * Live-Zustand der Brausteuerung (Polling der "Data"-Schnittstelle).
 *
 * Früher pollte nur die Steuerungsseite. Jetzt läuft das Polling global: die Kopfzeile zeigt auf jeder
 * Seite Temperatur/Status, und fällige Hinweise (Hopfengabe ...) erscheinen auch, wenn man gerade in den
 * Einstellungen ist.
 */
import BoostStatus from "@/enums/BoostStatus";
import WebConn from "@/helpers/webConn";
import type { IDataPacket } from "@/interfaces/IDataPacket";
import type { IExecutionStep } from "@/interfaces/IExecutionStep";
import type { INotification } from "@/interfaces/INotification";
import type { ITempSensor } from "@/interfaces/ITempSensor";
import { defineStore } from "pinia";
import { computed, ref } from "vue";

export interface ICurrentStep {
  index: number;
  count: number;
  name: string;
  hold: boolean;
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
export interface IDueNotification {
  name: string;
  message: string;
  seq: number;
}

export const useLiveStore = defineStore("live", () => {
  let webConn: WebConn | null = null;

  const loaded = ref(false);
  const status = ref<string>("");
  const stirStatus = ref<string>("");
  const temperature = ref<number | null>(null);
  const outputPercent = ref<number | null>(null);
  const targetTemperature = ref<number | null>(null);
  const manualOverrideTemperature = ref<number | null>(null);
  const manualOverrideOutput = ref<number | null>(null);
  const inOverTime = ref(false);
  const boostStatus = ref<BoostStatus>(BoostStatus.Off);
  const sensorFault = ref(false);
  const fault = ref<string | null>(null);
  const paused = ref(false);
  const running = ref(false);
  const runningSchedule = ref<string | null>(null);
  const currentStep = ref<ICurrentStep | null>(null);
  const nextNotification = ref<INextNotification | null>(null);
  const ble = ref<IBleStatus | null>(null);
  const boilTemp = ref<number | null>(null);
  const sensorReadings = ref<Array<ISensorReading>>([]);
  const tempSensors = ref<Array<ITempSensor>>([]);

  const executionSteps = ref<Array<IExecutionStep & { name?: string; hold?: boolean; mashStepIndex?: number; cooling?: boolean }>>([]);
  const notifications = ref<Array<INotification>>([]);

  // Temperaturverlauf (die Engine loggt nur Änderungen)
  const tempLog = ref<Array<IDataPacket>>([]);
  let lastLogDate: number | null = null;
  let lastRunningVersion = -1;

  // Uhrabgleich: Restzeiten mit der Uhr des ESP rechnen
  const serverOffsetMs = ref(0);
  const nowTick = ref(Date.now());
  const serverNow = computed(() => nowTick.value + serverOffsetMs.value);

  // fällige Hinweise (die Oberfläche zeigt sie an); seq erhöht sich je Hinweis
  const dueNotification = ref<IDueNotification | null>(null);
  let dueSeq = 0;

  const notificationKey = (n: INextNotification | null) => (n == null ? null : `${n.name}\n${n.message}`);

  const fetchRunningSchedule = async () => {
    if (webConn == null) {
      return;
    }
    const r = await webConn.doPostRequest({ command: "GetRunningSchedule", data: null });
    if (r.success && r.data) {
      executionSteps.value = r.data.steps ?? [];
      notifications.value = r.data.notifications ?? [];
      lastRunningVersion = r.data.version;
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

  const mergeTempLog = (incoming: Array<IDataPacket>) => {
    if (incoming.length === 0) {
      return;
    }
    const byTime = new Map<number, number>();
    tempLog.value.forEach((p) => byTime.set(p.time, p.temp));
    incoming.forEach((p) => byTime.set(p.time, p.temp));
    tempLog.value = [...byTime.entries()]
      .map(([time, temp]) => ({ time, temp }))
      .sort((a, b) => a.time - b.time)
      .slice(-3000);
  };

  const refresh = async (): Promise<boolean> => {
    if (webConn == null) {
      return false;
    }
    const r = await webConn.doPostRequest({ command: "Data", data: { lastDate: lastLogDate } });
    if (!r.success || r.data == null) {
      return false;
    }
    const d = r.data;

    if (typeof d.serverTime === "number") {
      serverOffsetMs.value = d.serverTime * 1000 - Date.now();
    }

    // Wechselt der nächste offene Hinweis während des Laufs, ist der vorige fällig geworden
    const prev = nextNotification.value;
    const newNext: INextNotification | null = d.nextNotification ?? null;
    if (d.running && running.value && prev != null && notificationKey(prev) !== notificationKey(newNext)) {
      dueSeq += 1;
      dueNotification.value = { name: prev.name, message: prev.message, seq: dueSeq };
    }
    nextNotification.value = newNext;

    const wasRunning = running.value;
    status.value = d.status ?? "";
    stirStatus.value = d.stirStatus ?? "";
    temperature.value = d.sensorFault === true || typeof d.temp !== "number" ? null : d.temp;
    outputPercent.value = typeof d.output === "number" ? d.output : null;
    manualOverrideOutput.value = d.manualOverrideOutput ?? null;
    manualOverrideTemperature.value = d.manualOverrideTargetTemp ?? null;
    targetTemperature.value = typeof d.targetTemp === "number" ? d.targetTemp : null;
    inOverTime.value = d.inOverTime === true;
    boostStatus.value = d.boostStatus ?? BoostStatus.Off;
    sensorFault.value = d.sensorFault === true;
    fault.value = d.fault ?? null;
    paused.value = d.paused === true;
    running.value = d.running === true;
    runningSchedule.value = d.schedule ?? null;
    currentStep.value = d.currentStep ?? null;
    ble.value = d.ble ?? null;
    boilTemp.value = typeof d.boilTemp === "number" ? d.boilTemp : null;
    sensorReadings.value = Array.isArray(d.temps) ? d.temps : [];

    // neuer Lauf: Verlauf neu beginnen
    if (running.value && !wasRunning && loaded.value) {
      tempLog.value = [];
    }
    if (typeof d.lastLogDateTime === "number" && d.lastLogDateTime > 0) {
      lastLogDate = d.lastLogDateTime;
    }
    mergeTempLog(Array.isArray(d.tempLog) ? d.tempLog : []);

    if (running.value && lastRunningVersion !== d.runningVersion) {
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

  const poll = async () => {
    pollTimer = null;
    const ok = await refresh();
    failures = ok ? 0 : failures + 1;
    let delay = document.hidden ? 10000 : 2000;
    if (failures > 0) {
      delay = Math.min(15000, 2000 * 2 ** Math.min(failures - 1, 3));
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
    lastLogDate = null;
  };

  // ---------------------------------------------------------------- abgeleitete Werte
  const boiling = computed(() => boilTemp.value != null && targetTemperature.value != null && running.value && targetTemperature.value >= boilTemp.value - 0.05);

  const stepRemaining = computed(() => (currentStep.value == null ? null : currentStep.value.endTime - serverNow.value / 1000));

  // Zustand für Farben/Badges: fault > sensor > paused > running > idle
  const tone = computed<"error" | "warning" | "info" | "success" | "idle">(() => {
    if (fault.value) {
      return "error";
    }
    if (sensorFault.value) {
      return running.value ? "error" : "warning";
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
    outputPercent,
    targetTemperature,
    manualOverrideTemperature,
    manualOverrideOutput,
    inOverTime,
    boostStatus,
    sensorFault,
    fault,
    paused,
    running,
    runningSchedule,
    currentStep,
    nextNotification,
    ble,
    boilTemp,
    sensorReadings,
    tempSensors,
    executionSteps,
    notifications,
    tempLog,
    serverOffsetMs,
    serverNow,
    dueNotification,
    boiling,
    stepRemaining,
    tone,
    start,
    stop,
    pollNow,
    resetLog,
    fetchSensors,
  };
});
