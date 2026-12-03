/*
 * Mock der ESP-Brew-Engine-API für die UI-Entwicklung (nur Dev-Server, nie im Build; siehe vite.config.ts).
 * Verbindlicher Vertrag: docs/API.md.
 *
 *   MOCK=1 yarn dev                 -> simulierte Engine mit Kesselmodell
 *   MOCK_SPEED=20                   -> Zeitraffer (Faktor)
 *   MOCK_FAULT=sensor               -> kein gültiger Messwert (Start -> NO_SENSOR)
 *   MOCK_FAULT=overtemp             -> Übertemperatur 2 min (simuliert) nach dem ersten Start
 *   MOCK_FAULT=config               -> Ausgangspolarität nicht bestätigt (Start -> CONFIG_FAULT)
 *   MOCK_RESUME=1                   -> wiederaufnehmbarer Lauf nach "brownout"
 *   MOCK_PIN=1234                   -> API-PIN gesetzt (Header X-Brew-Pin)
 *   MOCK_DEFAULT_AP=1               -> Access Point mit Standardpasswort (Risiko nicht akzeptiert)
 *   MOCK_LOG_POINTS=1200            -> Temperaturlog mit so vielen alten Punkten vorbelegen (Stückelung testen)
 *
 * Der Ablauf eines Plans ist der Firmware (brew-engine.cpp, loadSchedule/controlTick/skipStep)
 * nachgebildet: Ausführungsschritte mit Zeitpunkten, Überzeit am Rampenende (extendIfNeeded),
 * Verschiebung aller folgenden Zeiten. Das Kesselmodell ist grob (Volumen kettleVolumeL bzw. 25 l,
 * Heizleistung aus den Heizstäben, Verluste proportional zur Temperaturdifferenz).
 */
import type { Connect, Plugin } from "vite";

type Json = any;
type PumpMode = "keep" | "on" | "off";
type NotificationRef = "start" | "stepStart" | "stepEnd";

// ------------------------------------------------------------------ Optionen
const env = process.env;
const speed = Math.max(0.1, Number(env.MOCK_SPEED ?? "1") || 1);
const faultMode = env.MOCK_FAULT ?? "";
const resumeMode = env.MOCK_RESUME === "1";
const defaultApMode = env.MOCK_DEFAULT_AP === "1";
const logPrefill = Math.max(0, Math.min(5000, Math.floor(Number(env.MOCK_LOG_POINTS ?? "0") || 0)));
const initialPin = /^\d{4,8}$/.test(env.MOCK_PIN ?? "") ? (env.MOCK_PIN as string) : "";
if (env.MOCK_PIN && !initialPin) {
  console.warn("[mock] MOCK_PIN ignoriert: 4-8 Ziffern erwartet");
}

// simulierte Uhr der Steuerung (Unix-Sekunden, im Zeitraffer)
const t0 = Date.now();
const now = () => Math.floor((t0 + (Date.now() - t0) * speed) / 1000);
const bootTime = now() - (resumeMode ? 8 : 0);

const LOG_MAX = 5000;
const LOG_CHUNK = 120;
const EVENTS_IN_DATA = 20;
const REQUEST_CACHE = 16;
const REACH_MARGIN = 0.5;
const AMBIENT = 18;

const r1 = (x: number) => Math.round(x * 10) / 10;
const r2 = (x: number) => Math.round(x * 100) / 100;
const isNum = (x: unknown): x is number => typeof x === "number" && Number.isFinite(x);

// ------------------------------------------------------------------ Einstellungen
const schedules: Json[] = [
  {
    name: "Pils (Stufenmaische)",
    boil: false,
    temporary: false,
    nextSchedule: "Kochen 70 min",
    steps: [
      { index: 0, name: "Einmaischen", temperature: 57, stepTime: 0, time: 10, extendStepTimeIfNeeded: true, allowBoost: false, waitForConfirm: true, strikeTemp: 60, confirmAtEnd: false, pump: "on" },
      { index: 1, name: "Maltoserast", temperature: 63, stepTime: 6, time: 40, extendStepTimeIfNeeded: true, allowBoost: false, waitForConfirm: false, strikeTemp: 0, confirmAtEnd: false, pump: "keep" },
      { index: 2, name: "Verzuckerung", temperature: 72, stepTime: 9, time: 20, extendStepTimeIfNeeded: true, allowBoost: false, waitForConfirm: false, strikeTemp: 0, confirmAtEnd: false, pump: "keep" },
      { index: 3, name: "Abmaischen", temperature: 78, stepTime: 6, time: 5, extendStepTimeIfNeeded: true, allowBoost: false, waitForConfirm: false, strikeTemp: 0, confirmAtEnd: true, pump: "keep" },
    ],
    notifications: [
      { name: "Nachguss aufheizen", message: "Nachgusswasser (78 °C) aufheizen.", timeFromStart: 45, buzzer: false, ref: "start", stepIndex: 0 },
      { name: "Jodprobe", message: "Jodprobe machen.", timeFromStart: 15, buzzer: true, ref: "stepStart", stepIndex: 2 },
      { name: "Läutern vorbereiten", message: "Läuterbottich bereitstellen.", timeFromStart: 3, buzzer: true, ref: "stepEnd", stepIndex: 3 },
    ],
  },
  {
    name: "Kochen 70 min",
    boil: true,
    temporary: false,
    nextSchedule: null,
    steps: [{ index: 0, name: "Kochen", temperature: 100, stepTime: 0, time: 70, extendStepTimeIfNeeded: true, allowBoost: true, waitForConfirm: false, strikeTemp: 0, confirmAtEnd: false, pump: "keep" }],
    notifications: [
      { name: "Bitterhopfen", message: "Bitterhopfen geben (60 min).", timeFromStart: 60, buzzer: true, ref: "stepEnd", stepIndex: 0 },
      { name: "Aromahopfen", message: "Aromahopfen geben (10 min).", timeFromStart: 10, buzzer: true, ref: "stepEnd", stepIndex: 0 },
      { name: "Kochende", message: "Heizung aus, Whirlpool starten.", timeFromStart: 0, buzzer: true, ref: "stepEnd", stepIndex: 0 },
    ],
  },
  {
    name: "Kurztest",
    boil: false,
    temporary: false,
    nextSchedule: null,
    steps: [
      { index: 0, name: "Aufheizen", temperature: 30, stepTime: 0, time: 3, extendStepTimeIfNeeded: true, allowBoost: false, waitForConfirm: false, strikeTemp: 0, confirmAtEnd: false, pump: "keep" },
      { index: 1, name: "Rast", temperature: 32, stepTime: 2, time: 4, extendStepTimeIfNeeded: true, allowBoost: false, waitForConfirm: false, strikeTemp: 0, confirmAtEnd: false, pump: "keep" },
    ],
    notifications: [
      { name: "Start + 1 min", message: "Hinweis 1 min nach Programmstart.", timeFromStart: 1, buzzer: true, ref: "start", stepIndex: 0 },
      { name: "Rast + 1 min", message: "1 min nach Beginn der Haltezeit.", timeFromStart: 1, buzzer: true, ref: "stepStart", stepIndex: 1 },
      { name: "Rast - 1 min", message: "1 min vor Ende der Haltezeit.", timeFromStart: 1, buzzer: false, ref: "stepEnd", stepIndex: 1 },
    ],
  },
];

const pid: Json = {
  kP: 10,
  kI: 0.02,
  kD: 2,
  boilkP: 10,
  boilkI: 0.02,
  boilkD: 2,
  pidLoopTime: 10,
  stepInterval: 30,
  boostModeUntil: 85,
  boostOffsetK: 8,
  boilTemperature: 100,
  boilPower: 85,
  maxBoilMinutes: 150,
  maxRunHours: 6,
  maxOvertimeMinutes: 180,
  kettleVolumeL: 25,
};
// Bereiche laut Vertrag bzw. Oberfläche
const pidRanges: Record<string, [number, number]> = {
  boostOffsetK: [1, 30],
  maxBoilMinutes: [30, 600],
  maxRunHours: [1, 24],
  maxOvertimeMinutes: [10, 600],
  kettleVolumeL: [0, 500],
  boilTemperature: [80, 105],
  boilPower: [10, 100],
  boostModeUntil: [0, 100],
  pidLoopTime: [1, 600],
  stepInterval: [1, 600],
};

const system: Json = {
  onewirePin: 17,
  displaySclPin: 22,
  displaySdaPin: 21,
  displayAddress: 39,
  stirPin: 18,
  stirButtonPin: 13,
  scheduleButtonPin: 14,
  nextScheduleButtonPin: 26,
  buzzerPin: 5,
  buzzerTime: 2,
  invertOutputs: false,
  mqttUri: "",
  temperatureScale: 0,
  appHeatAllowed: false,
  heatRequiresPump: false,
  acceptDefaultApPassword: false,
};
const PIN_FIELDS = ["onewirePin", "displaySclPin", "displaySdaPin", "stirPin", "stirButtonPin", "scheduleButtonPin", "nextScheduleButtonPin", "buzzerPin"];
const OUTPUT_PIN_FIELDS = ["displaySclPin", "displaySdaPin", "stirPin", "buzzerPin"];
let apiPin = initialPin;
let outputPolarityConfirmed = faultMode !== "config";

const sensors: Json[] = faultMode === "sensor" ? [] : [{ id: "2882736110000012", name: "Kessel", color: "#ffa407", show: true, useForControl: true, connected: true, compensateAbsolute: 0, compensateRelative: 1, lastTemp: 18.4 }];
const heaters: Json[] = [
  { id: 1, name: "Heizstab 1", preference: 1, pinNr: 32, watt: 1500, useForMash: true, useForBoil: true },
  { id: 2, name: "Heizstab 2", preference: 2, pinNr: 33, watt: 1500, useForMash: true, useForBoil: true },
];
const wifi: Json = { ssid: "", password: "", enableAP: true, maxPower: 80 };

// ------------------------------------------------------------------ Laufzustand
interface ExecStep {
  time: number;
  temperature: number;
  extendIfNeeded: boolean;
  allowBoost: boolean;
  cooling: boolean;
  mashStep: number;
  name: string;
  hold: boolean;
  // intern: an diesem Punkt auf Bestätigung warten (start = waitForConfirm, end = confirmAtEnd)
  confirm?: "start" | "end";
  strike?: boolean;
  // intern: Punkt nach dem Einmaischen, Rasttemperatur muss von beiden Seiten erreicht sein
  afterStrike?: boolean;
}
interface RunNotification {
  name: string;
  message: string;
  timeFromStart: number;
  buzzer: boolean;
  ref: NotificationRef;
  stepIndex: number;
  timePoint: number;
  done: boolean;
}
interface BrewEvent {
  seq: number;
  kind: "notification" | "confirm" | "finished" | "fault";
  name: string;
  message: string;
  time: number;
}
interface AwaitingConfirm {
  seq: number;
  name: string;
  message: string;
  kind: "start" | "end";
  since: number;
}

const state = {
  kettle: resumeMode ? 61.3 : 18.4, // wahre Kesseltemperatur (°C), Fühler misst mit Kompensation
  target: 0,
  output: 0,
  status: "Idle",
  overrideTemp: null as number | null,
  overrideOutput: null as number | null,
  fault: null as string | null,
  faultCode: null as string | null,
  faultAcked: true,
  overtempTripped: false,
  stir: "Idle",
  heatWaitPump: false,
  resetReason: resumeMode ? "brownout" : "power_on",
  resume: (resumeMode ? { schedule: "Pils (Stufenmaische)", stepIndex: 1, stepName: "Maltoserast", remainingSeconds: 1500, savedAt: bootTime - 95, manualTarget: null, paused: false, overrideTarget: null } : null) as Json,
  runningVersion: 0,
  notifySeq: 0,
  notifyAckSeq: 0,
  events: [] as BrewEvent[],
  log: [] as { time: number; temp: number }[],
  brewLog: [] as { time: number; type: string; text: string }[],
  lastSim: now(),
};

const run = {
  active: false,
  manual: false,
  boilRun: false,
  schedule: null as Json,
  steps: [] as ExecStep[],
  idx: 0,
  notifications: [] as RunNotification[],
  paused: false,
  inOverTime: false,
  overTimeStart: 0,
  awaiting: null as AwaitingConfirm | null,
  startedAt: 0,
  boilSince: null as number | null,
  boost: 0 as 0 | 1 | 2,
  boostDone: false,
  boostRestMax: 0,
  boostRestSince: 0,
  versionDirty: false,
};

// ------------------------------------------------------------------ Hilfsfunktionen
const controlSensor = (): Json | undefined => sensors.find((s) => s.useForControl && s.connected) ?? sensors.find((s) => s.connected);
const sensorFault = () => faultMode === "sensor" || controlSensor() == null;
const rawTemp = () => state.kettle;
const measured = () => {
  const s = controlSensor();
  if (!s) return Number.NaN;
  return (rawTemp() + (Number(s.compensateAbsolute) || 0)) * (Number(s.compensateRelative) || 1);
};
const boilPoint = () => Number(pid.boilTemperature) || 100;
const heaterWatts = (boil: boolean) => heaters.filter((h) => (boil ? h.useForBoil : h.useForMash)).reduce((a, h) => a + (Number(h.watt) || 0), 0);
const volumeL = () => (Number(pid.kettleVolumeL) > 0 ? Number(pid.kettleVolumeL) : 25);
const configFault = (): string | null => (outputPolarityConfirmed ? null : "Output polarity not confirmed");
const defaultApPassword = () => defaultApMode && !system.acceptDefaultApPassword;

const brewEvent = (type: string, text: string, time = now()) => {
  state.brewLog.push({ time, type, text });
  if (state.brewLog.length > 500) state.brewLog.shift();
};

const fireEvent = (kind: BrewEvent["kind"], name: string, message: string, time: number): number => {
  state.notifySeq += 1;
  state.events.push({ seq: state.notifySeq, kind, name, message, time });
  if (state.events.length > 100) state.events.shift();
  return state.notifySeq;
};

const normalizeStep = (s: Json, i: number): Json => ({
  index: i,
  name: typeof s?.name === "string" ? s.name : "",
  temperature: Number(s?.temperature) || 0,
  stepTime: Math.max(0, Math.floor(Number(s?.stepTime) || 0)),
  time: Math.max(0, Math.floor(Number(s?.time) || 0)),
  extendStepTimeIfNeeded: s?.extendStepTimeIfNeeded === true,
  allowBoost: s?.allowBoost === true,
  waitForConfirm: s?.waitForConfirm === true,
  strikeTemp: isNum(s?.strikeTemp) ? s.strikeTemp : 0,
  confirmAtEnd: s?.confirmAtEnd === true,
  pump: s?.pump === "on" || s?.pump === "off" ? s.pump : "keep",
});

const normalizeNotification = (n: Json): Json => ({
  name: typeof n?.name === "string" ? n.name : "",
  message: typeof n?.message === "string" ? n.message : "",
  timeFromStart: Math.max(0, Math.floor(Number(n?.timeFromStart) || 0)),
  buzzer: n?.buzzer !== false,
  ref: n?.ref === "stepStart" || n?.ref === "stepEnd" ? n.ref : "start",
  stepIndex: isNum(n?.stepIndex) ? Math.floor(n.stepIndex) : 0,
});

// Nominale Dauer einer Rast (Rampe + Haltezeit) wie im Plan, für übersprungene Rasten (startStep)
const rampSeconds = (s: Json) => {
  const extend = s.extendStepTimeIfNeeded || s.waitForConfirm;
  const strikeExtra = s.waitForConfirm && s.strikeTemp > 0 && s.strikeTemp !== s.temperature ? 10 : 0;
  return (s.stepTime > 0 || extend ? Math.max(1, s.stepTime) * 60 : 10) + strikeExtra;
};

/*
 * Ausführungsschritte wie BrewEngine::loadSchedule:
 *  - Startpunkt (mashStep -1) mit aktueller Temperatur
 *  - je Rast: Rampe (stepTime, Teilschritte je stepInterval, nur bei > 1 K Unterschied), letzter
 *    Rampenpunkt mit extendIfNeeded; stepTime 0 + extendStepTimeIfNeeded -> 1-min-Rampe mit Überzeit
 *    (die Haltezeit beginnt erst bei erreichter Temperatur); stepTime 0 ohne extend -> Sprung in
 *    10 s, die Haltezeit läuft ab Start
 *  - waitForConfirm: Rampe auf strikeTemp (bzw. Rasttemperatur), dort warten (immer mit Überzeit),
 *    nach der Bestätigung bei strikeTemp ein Punkt auf Rasttemperatur mit Überzeit
 *  - Haltepunkt (hold) am Ende der Haltezeit, mit confirmAtEnd dort warten
 */
const buildRun = (sched: Json, startStep: number, resumeHoldSeconds: number | null) => {
  const t = now();
  const steps: ExecStep[] = [];
  const holdStart: Record<number, number> = {};
  const holdEnd: Record<number, number> = {};
  const stepInterval = Math.max(1, Number(pid.stepInterval) || 60);
  let prevTime = t;
  let prevTemp = measured();
  steps.push({ time: t, temperature: r1(prevTemp), extendIfNeeded: false, allowBoost: false, cooling: false, mashStep: -1, name: "", hold: false });

  const list: Json[] = sched.steps.map(normalizeStep);
  for (let i = startStep; i < list.length; i++) {
    const s = list[i];
    const resumed = resumeHoldSeconds != null && i === startStep;
    // fortgesetzte Rast: Bestätigung war schon erfolgt, Haltezeit erst nach erreichter Temperatur weiter
    const confirmStart = s.waitForConfirm && !resumed;
    const strike = confirmStart && s.strikeTemp > 0 && s.strikeTemp !== s.temperature;
    const rampTarget = strike ? s.strikeTemp : s.temperature;
    const extend = s.extendStepTimeIfNeeded || confirmStart || resumed;
    const fromTemp = prevTemp;

    if (s.stepTime > 0 || extend) {
      const stepTime = s.stepTime > 0 ? s.stepTime : 1;
      const end = prevTime + stepTime * 60;
      const subSteps = s.allowBoost ? 1 : Math.max(1, Math.floor((stepTime * 60) / stepInterval));
      const diffPer = (rampTarget - prevTemp) / subSteps;
      let prevStepTemp = prevTemp;
      for (let j = 0; j < subSteps; j++) {
        const lastSub = j === subSteps - 1;
        let time = prevTime + (j + 1) * stepInterval;
        if (lastSub || time > end) time = end;
        const temp = lastSub ? rampTarget : prevTemp + diffPer * (j + 1);
        if (Math.abs(temp - prevStepTemp) > 1 || lastSub) {
          steps.push({
            time,
            temperature: r2(temp),
            extendIfNeeded: lastSub && extend,
            allowBoost: s.allowBoost,
            cooling: rampTarget < fromTemp - 0.01,
            mashStep: i,
            name: s.name,
            hold: false,
            ...(lastSub && confirmStart ? { confirm: "start" as const, strike } : {}),
          });
          prevStepTemp = temp;
        }
      }
      prevTime = end;
    } else {
      prevTime += 10;
      steps.push({ time: prevTime, temperature: rampTarget, extendIfNeeded: false, allowBoost: s.allowBoost, cooling: rampTarget < fromTemp - 0.01, mashStep: i, name: s.name, hold: false });
    }
    prevTemp = rampTarget;

    if (strike) {
      // nach dem Einmaischen: Rasttemperatur erreichen, erst dann beginnt die Haltezeit
      prevTime += 10;
      steps.push({ time: prevTime, temperature: s.temperature, extendIfNeeded: true, allowBoost: false, cooling: s.temperature < s.strikeTemp, mashStep: i, name: s.name, hold: false, afterStrike: true });
      prevTemp = s.temperature;
    }

    const holdSeconds = resumed ? Math.max(0, Math.floor(resumeHoldSeconds as number)) : s.time * 60;
    holdStart[i] = prevTime;
    prevTime += holdSeconds;
    holdEnd[i] = prevTime;
    steps.push({
      time: prevTime,
      temperature: s.temperature,
      extendIfNeeded: false,
      allowBoost: false,
      cooling: false,
      mashStep: i,
      name: s.name,
      hold: true,
      ...(s.confirmAtEnd ? { confirm: "end" as const } : {}),
    });
  }

  // Hinweise: start relativ zum Programmstart (abzüglich übersprungener Rasten),
  // stepStart/stepEnd relativ zu Beginn/Ende der Haltezeit
  let skipped = 0;
  for (let i = 0; i < startStep; i++) skipped += rampSeconds(list[i]) + list[i].time * 60;
  let anchor = t;
  if (resumeHoldSeconds != null && list[startStep]) {
    // fortgesetzte Rast: bereits abgelaufener Teil zählt als übersprungen, Anker ist der Beginn der Haltezeit
    skipped += rampSeconds(list[startStep]) + Math.max(0, list[startStep].time * 60 - resumeHoldSeconds);
    anchor = holdStart[startStep];
  }
  const notifications: RunNotification[] = [];
  for (const raw of sched.notifications ?? []) {
    const n = normalizeNotification(raw);
    let tp: number;
    if (n.ref === "start") {
      if (n.timeFromStart * 60 < skipped) continue;
      tp = anchor + n.timeFromStart * 60 - skipped;
    } else {
      if (n.stepIndex < startStep || n.stepIndex >= list.length) continue;
      if (n.ref === "stepStart") {
        tp = holdStart[n.stepIndex] + n.timeFromStart * 60;
      } else {
        tp = holdEnd[n.stepIndex] - n.timeFromStart * 60;
      }
      if (resumeHoldSeconds != null && n.stepIndex === startStep && tp < holdStart[startStep]) continue;
    }
    notifications.push({ ...n, timePoint: tp, done: false });
  }
  notifications.sort((a, b) => a.timePoint - b.timePoint);
  return { steps, notifications };
};

const applyPump = (mashStep: number) => {
  const s = run.schedule?.steps?.[mashStep];
  if (!s) return;
  if (s.pump === "on") state.stir = "Running";
  if (s.pump === "off") state.stir = "Idle";
};

const stopRun = () => {
  run.active = false;
  run.paused = false;
  run.awaiting = null;
  run.inOverTime = false;
  run.boost = 0;
  run.boilSince = null;
  state.overrideOutput = null;
  state.output = 0;
  state.target = 0;
  state.heatWaitPump = false;
};

const triggerFault = (code: string, text: string, t: number) => {
  stopRun();
  state.fault = text;
  state.faultCode = code;
  state.faultAcked = false;
  state.status = code === "OVERTEMP" ? "Overtemperature" : "Fault";
  fireEvent("fault", code, text, t);
  brewEvent("fault", `${code}: ${text}`, t);
};

const finishRun = (t: number) => {
  const name = run.manual ? "" : (run.schedule?.name ?? "");
  stopRun();
  state.status = "Finished";
  fireEvent("finished", name, "Program finished", t);
  brewEvent("finished", `Program finished${name ? `: ${name}` : ""}`, t);
};

const shiftSteps = (from: number, delta: number) => {
  for (let i = from; i < run.steps.length; i++) run.steps[i].time += delta;
};
const shiftPending = (delta: number) => {
  for (const n of run.notifications) if (!n.done) n.timePoint += delta;
};

const fireDue = (t: number) => {
  if (run.inOverTime) return; // wie die Firmware: keine Hinweise während der Überzeit
  for (const n of run.notifications) {
    if (!n.done && n.timePoint <= t) {
      n.done = true;
      fireEvent("notification", n.name, n.message, t);
      brewEvent("notification", n.name, t);
    }
  }
};

// nach einem Schrittwechsel: neue Rast (Pumpe, manueller Sollwert endet) oder Programmende
const afterAdvance = (prevMashStep: number, t: number) => {
  run.boost = 0;
  run.boostDone = false;
  run.versionDirty = true;
  if (run.idx >= run.steps.length) {
    fireDue(t);
    finishRun(t);
    return;
  }
  const next = run.steps[run.idx];
  if (next.mashStep !== prevMashStep) {
    state.overrideTemp = null;
    applyPump(next.mashStep);
    brewEvent("step", `Step ${next.mashStep + 1}: ${next.name}`, t);
  }
};

const startAwaiting = (step: ExecStep, t: number) => {
  const kind = step.confirm as "start" | "end";
  const message = kind === "end" ? `Rest "${step.name}" finished, holding ${r1(step.temperature)} °C - confirm to continue` : step.strike ? `Strike temperature ${r1(step.temperature)} °C reached - add the malt and confirm` : `${r1(step.temperature)} °C reached - confirm to continue`;
  const seq = fireEvent("confirm", step.name, message, t);
  run.awaiting = { seq, name: step.name, message, kind, since: t };
  brewEvent("confirm", `Waiting for confirmation: ${step.name}`, t);
};

const advance = (t: number) => {
  const cur = run.steps[run.idx];
  if (cur.confirm && run.awaiting == null) {
    startAwaiting(cur, t);
    return;
  }
  run.idx += 1;
  afterAdvance(cur.mashStep, t);
};

// ein Regelzyklus (Sekundentakt der simulierten Zeit), wie BrewEngine::controlTick
const controlTick = (t: number, dt: number) => {
  if (!run.active) return;

  // Übertemperatur-Simulation: einmalig 2 min nach dem ersten Start
  if (faultMode === "overtemp" && !state.overtempTripped && t - run.startedAt >= 120) {
    state.overtempTripped = true;
    triggerFault("OVERTEMP", "Overtemperature: 108.6 °C measured, limit 105 °C", t);
    return;
  }

  // Sicherheitsgrenzen
  if (run.boilSince != null && t - run.boilSince > (Number(pid.maxBoilMinutes) || 150) * 60) {
    triggerFault("MAX_BOIL_TIME", `Boiling longer than ${pid.maxBoilMinutes} min`, t);
    return;
  }
  if (run.manual) {
    if (t - run.startedAt > (Number(pid.maxRunHours) || 6) * 3600) {
      triggerFault("MAX_RUN_TIME", `Run without schedule longer than ${pid.maxRunHours} h`, t);
      return;
    }
    state.target = state.overrideTemp ?? 0;
    return;
  }

  // Halt: Pause, Fühlerausfall oder Warten auf Bestätigung -> alle ausstehenden Zeiten wandern mit
  if (run.paused || sensorFault() || run.awaiting) {
    shiftSteps(run.idx, dt);
    shiftPending(dt);
    run.versionDirty = true;
    const cur = run.steps[run.idx];
    if (cur) state.target = state.overrideTemp ?? cur.temperature;
    return;
  }

  const next = run.steps[run.idx];
  if (!next) {
    finishRun(t);
    return;
  }
  state.target = state.overrideTemp ?? next.temperature;
  const reachTarget = Math.min(state.target, boilPoint());
  const margin = state.target >= boilPoint() ? Math.max(REACH_MARGIN, 1) : REACH_MARGIN;
  const temp = measured();

  if (t >= next.time) {
    const missing = next.afterStrike ? Math.abs(reachTarget - temp) : next.cooling ? temp - reachTarget : reachTarget - temp;
    if (next.extendIfNeeded && !run.inOverTime && missing >= margin) {
      run.inOverTime = true;
      run.overTimeStart = t;
      brewEvent("overtime", "OverTime Start", t);
    } else if (run.inOverTime) {
      if (missing <= margin) {
        run.inOverTime = false;
        brewEvent("overtime", "OverTime Done", t);
        // recalculateScheduleAfterOverTime: alle folgenden Zeiten und alle Hinweise verschieben
        const extra = t - next.time;
        shiftSteps(run.idx, extra);
        shiftPending(extra);
        run.versionDirty = true;
        advance(t);
      } else if (t - run.overTimeStart > (Number(pid.maxOvertimeMinutes) || 180) * 60) {
        triggerFault("MAX_OVERTIME", `Overtime longer than ${pid.maxOvertimeMinutes} min`, t);
        return;
      }
    } else {
      advance(t);
    }
  }
  if (run.active) fireDue(t);
};

// Heizleistung wie PID/Boost/Kochleistung, nur grob
const computeOutput = (t: number) => {
  state.heatWaitPump = false;
  if (!run.active || sensorFault() || configFault()) {
    state.output = 0;
    return;
  }
  const temp = measured();
  const target = state.target;
  if (target <= 0) {
    state.output = 0;
    return;
  }
  let out: number;
  const next = run.manual ? undefined : run.steps[run.idx];
  const boilTarget = target >= boilPoint() - 0.05;
  if (next?.allowBoost && !run.boostDone && !run.awaiting) {
    const offset = Number(pid.boostOffsetK) || 8;
    if (run.boost === 0 && temp < target - offset) run.boost = 1;
    if (run.boost === 1 && temp >= target - offset) {
      run.boost = 2;
      run.boostRestMax = temp;
      run.boostRestSince = t;
    }
    if (run.boost === 2) {
      run.boostRestMax = Math.max(run.boostRestMax, temp);
      if (temp < run.boostRestMax - 0.2 || t - run.boostRestSince > 15 * 60 || temp >= target - REACH_MARGIN) {
        run.boost = 0;
        run.boostDone = true;
      }
    }
  } else if (run.boost !== 0 && (!next?.allowBoost || run.awaiting)) {
    run.boost = 0;
  }
  if (run.boost === 1) out = 100;
  else if (run.boost === 2) out = 0;
  else if (boilTarget && temp >= boilPoint() - 1) out = Number(pid.boilPower) || 85;
  else out = Math.round(Math.max(0, Math.min(100, (target - temp) * 25 + 8)));
  if (state.overrideOutput != null) out = state.overrideOutput;
  if (system.heatRequiresPump && state.stir !== "Running") {
    // Verriegelung: ohne Pumpe/Rührwerk keine Heizleistung
    state.heatWaitPump = out > 0;
    out = 0;
  }
  state.output = out;

  // Kochzeit für die Sicherheitsgrenze
  if (boilTarget && temp >= boilPoint() - 1) run.boilSince ??= t;
  else run.boilSince = null;
};

let lastLogTime = 0;
const logPoint = (t: number) => {
  if (sensorFault()) return;
  const temp = r1(measured());
  const last = state.log[state.log.length - 1];
  if (last == null || (t - lastLogTime >= 5 && (Math.abs(last.temp - temp) >= 0.1 || t - last.time >= 60))) {
    state.log.push({ time: t, temp });
    lastLogTime = t;
    if (state.log.length > LOG_MAX) state.log.shift();
  }
};

const simulate = () => {
  const target = now();
  let guard = 0;
  while (state.lastSim < target && guard < 20000) {
    guard++;
    const dt = 1;
    state.lastSim += dt;
    const t = state.lastSim;
    controlTick(t, dt);
    computeOutput(t);
    // Kesselmodell: Heizleistung minus Verluste proportional zur Temperaturdifferenz
    const powerW = heaterWatts(run.boilRun) * (state.output / 100);
    const lossW = 9 * (state.kettle - AMBIENT);
    state.kettle = Math.min(boilPoint() + 0.1, state.kettle + ((powerW - lossW) * dt) / (volumeL() * 4186));
    logPoint(t);
  }
  state.lastSim = Math.max(state.lastSim, target);
  if (run.versionDirty) {
    run.versionDirty = false;
    state.runningVersion++;
  }
};

// Log vorbelegen: früherer Aufheizvorgang, Zeiten vor dem Start des Mocks
if (logPrefill > 0 && faultMode !== "sensor") {
  for (let i = logPrefill; i > 0; i--) {
    const k = (logPrefill - i) / logPrefill;
    const temp = AMBIENT + 50 * Math.min(1, k * 1.6) - 6 * Math.max(0, k - 0.7);
    state.log.push({ time: bootTime - i * 10, temp: r1(temp + Math.sin(i / 7) * 0.2) });
  }
  lastLogTime = bootTime - 10;
}

// ------------------------------------------------------------------ Antworten
const ok = (data: Json = null) => ({ success: true, data, message: "" });
const fail = (code: string, message: string) => ({ success: false, data: null, message, code });

const READ_ONLY = new Set(["Data", "GetRunningSchedule", "GetMashSchedules", "GetPIDSettings", "GetTempSettings", "GetHeaterSettings", "GetSystemSettings", "GetWifiSettings", "GetStackInfo", "GetBrewLog"]);
const PIN_FREE = new Set([...READ_ONLY, "Stop"]);
// SaveTempSettings ist wie in der Firmware im Lauf erlaubt (Rettungsweg: ausgefallenen Regelfühler abwählen)
const blockedWhileRunning = ["Reboot", "FactoryReset", "BootIntoRecovery", "DetectTempSensors", "SaveSystemSettings", "ClearLog"];

// Log-Stückelung: Punkte neuer als lastDate, aufsteigend, höchstens LOG_CHUNK
const logChunk = (lastDate: unknown) => {
  const from = isNum(lastDate) ? lastDate : null;
  const newer = from == null ? state.log : state.log.filter((p) => p.time > from);
  const chunk = newer.slice(0, LOG_CHUNK).map((p) => ({ time: p.time, temp: r1(p.temp) }));
  return { chunk, complete: newer.length <= LOG_CHUNK, from };
};

const currentStepInfo = (): Json => {
  if (!run.active || run.manual || run.idx >= run.steps.length) return null;
  const cur = run.steps[run.idx];
  let last = run.idx;
  while (last + 1 < run.steps.length && run.steps[last + 1].mashStep === cur.mashStep) last++;
  // Ziel der laufenden Phase: Rampenende (bzw. strikeTemp) oder Rasttemperatur
  let k = run.idx;
  if (!run.awaiting && !cur.hold) {
    while (k + 1 <= last && !run.steps[k + 1].hold && !run.steps[k].confirm) k++;
  }
  return {
    index: cur.mashStep,
    count: run.schedule?.steps?.length ?? 1,
    name: cur.name,
    hold: cur.hold,
    phase: run.awaiting ? "confirm" : cur.hold ? "hold" : "ramp",
    target: r1(run.steps[k].temperature),
    endTime: run.steps[last].time,
    programEndTime: run.steps[run.steps.length - 1].time,
  };
};

const dataPacket = (lastDate: unknown) => {
  const t = now();
  const { chunk, complete } = logChunk(lastDate);
  const nextN = run.active ? run.notifications.filter((n) => !n.done).sort((a, b) => a.timePoint - b.timePoint)[0] : undefined;
  const fault = sensorFault();
  const temp = fault ? 0 : r1(measured());
  const watts = heaterWatts(run.boilRun);
  return {
    temp,
    temps: fault ? [] : sensors.filter((s) => s.connected && s.show).map((s) => ({ sensor: s.id, temp: r1((rawTemp() + s.compensateAbsolute) * s.compensateRelative) })),
    tempUnit: "C",
    targetTemp: r1(state.target),
    manualOverrideTargetTemp: state.overrideTemp,
    output: state.output,
    manualOverrideOutput: state.overrideOutput,
    status: !run.active && state.resume ? "Resumable" : state.status,
    running: run.active,
    appSession: false,
    appDelayedStart: false,
    paused: run.paused,
    inOverTime: run.inOverTime,
    boostStatus: run.boost,
    stirStatus: state.stir,
    sensorFault: fault,
    fault: state.fault,
    faultCode: state.faultCode,
    faultAcked: state.faultAcked,
    configFault: configFault(),
    heatWaitPump: state.heatWaitPump,
    serverTime: t,
    uptime: t - bootTime,
    resetReason: state.resetReason,
    boilTemp: boilPoint(),
    schedule: run.active && !run.manual ? run.schedule.name : null,
    currentStep: currentStepInfo(),
    nextNotification: nextN ? { name: nextN.name, message: nextN.message, time: nextN.timePoint } : null,
    notifySeq: state.notifySeq,
    notifyAckSeq: state.notifyAckSeq,
    events: state.events.slice(-EVENTS_IN_DATA).map((e) => ({ ...e, acked: e.seq <= state.notifyAckSeq })),
    awaitingConfirm: run.awaiting ? { ...run.awaiting } : null,
    resume: state.resume ? { ...state.resume } : null,
    expectedRateKPerMin: Number(pid.kettleVolumeL) > 0 && watts > 0 ? r2((watts / (Number(pid.kettleVolumeL) * 4186)) * 60) : null,
    pinRequired: apiPin !== "",
    defaultApPassword: defaultApPassword(),
    appHeatAllowed: system.appHeatAllowed === true,
    ble: { connections: 0, enabled: true, interactionCode: 0, phase: "manual", sessionActive: false, taskStackFreeMin: 3200 },
    runningVersion: state.runningVersion,
    lastLogDateTime: state.log.length ? state.log[state.log.length - 1].time : 0,
    tempLog: chunk,
    logComplete: complete,
  };
};

// Startprüfungen in der Reihenfolge der Firmware-Sicherheit
const startBlocked = (): Json | null => {
  if (run.active) return fail("ALREADY_RUNNING", "A program is already running, stop it first");
  if (!state.faultAcked) return fail("FAULT_UNACKED", `Last safety shutdown not acknowledged: ${state.fault ?? ""}`);
  const cf = configFault();
  if (cf) return fail("CONFIG_FAULT", `Configuration fault: ${cf}`);
  if (sensorFault()) return fail("NO_SENSOR", "No valid temperature reading");
  return null;
};

const beginRun = (sched: Json | null, startStep: number, resumeHoldSeconds: number | null) => {
  const t = now();
  state.log = []; // wie die Firmware: neues Log je Lauf
  lastLogTime = 0;
  state.fault = null;
  state.faultCode = null;
  state.status = "Running";
  run.active = true;
  run.paused = false;
  run.inOverTime = false;
  run.awaiting = null;
  run.boost = 0;
  run.boostDone = false;
  run.boilSince = null;
  run.startedAt = t;
  state.overrideOutput = null;
  if (sched == null) {
    run.manual = true;
    run.schedule = null;
    run.steps = [];
    run.notifications = [];
    run.idx = 0;
    run.boilRun = (state.overrideTemp ?? 0) >= boilPoint() - 2;
    state.target = state.overrideTemp ?? 0;
    brewEvent("start", `Manual run, target ${state.target} °C`, t);
  } else {
    run.manual = false;
    run.schedule = { ...sched, steps: sched.steps.map(normalizeStep) };
    run.boilRun = sched.boil === true;
    state.overrideTemp = null;
    const built = buildRun(sched, startStep, resumeHoldSeconds);
    run.steps = built.steps;
    run.notifications = built.notifications;
    run.idx = 1;
    applyPump(startStep);
    brewEvent("start", `Start ${sched.name}${startStep > 0 ? ` at step ${startStep + 1}` : ""}${resumeHoldSeconds != null ? " (resumed)" : ""}`, t);
  }
  state.runningVersion++;
};

// ------------------------------------------------------------------ Plan-Prüfung
const validateSchedule = (data: Json): { error: Json } | { schedule: Json } => {
  if (data == null || typeof data !== "object") return { error: fail("INVALID", "Schedule object expected") };
  if (typeof data.name !== "string" || data.name.trim() === "" || data.name.length > 50) return { error: fail("INVALID", "Schedule name missing or too long (max 50)") };
  if (!Array.isArray(data.steps) || data.steps.length === 0 || data.steps.length > 30) return { error: fail("INVALID", "Schedule needs 1-30 steps") };
  const notifications = Array.isArray(data.notifications) ? data.notifications : [];
  if (notifications.length > 30) return { error: fail("INVALID", "At most 30 notifications") };
  const steps = data.steps.map(normalizeStep);
  for (const s of steps) {
    if (!(s.temperature > 0 && s.temperature <= 110)) return { error: fail("OUT_OF_RANGE", `Step "${s.name}": temperature must be > 0 and <= 110`) };
    if (s.strikeTemp < 0 || s.strikeTemp > 110) return { error: fail("OUT_OF_RANGE", `Step "${s.name}": strikeTemp must be 0-110`) };
    if (s.stepTime > 1440 || s.time > 1440) return { error: fail("OUT_OF_RANGE", `Step "${s.name}": times must be 0-1440 min`) };
  }
  const nots = notifications.map(normalizeNotification);
  for (const n of nots) {
    if (n.ref !== "start" && (n.stepIndex < 0 || n.stepIndex >= steps.length)) return { error: fail("INVALID", `Notification "${n.name}": stepIndex ${n.stepIndex} does not exist`) };
    if (n.timeFromStart > 1440) return { error: fail("OUT_OF_RANGE", `Notification "${n.name}": time must be 0-1440 min`) };
  }
  const nextSchedule = typeof data.nextSchedule === "string" && data.nextSchedule !== "" ? data.nextSchedule : null;
  return { schedule: { name: data.name, boil: data.boil === true, temporary: data.temporary === true, nextSchedule, steps, notifications: nots } };
};

// Pinkonflikte und ungeeignete Pins (0 = nicht belegt)
const pinProblems = (sys: Json): string[] => {
  const used = new Map<number, string[]>();
  const add = (pin: unknown, name: string) => {
    const p = Number(pin);
    if (!Number.isInteger(p) || p <= 0) return;
    used.set(p, [...(used.get(p) ?? []), name]);
  };
  for (const f of PIN_FIELDS) add(sys[f], f);
  for (const h of heaters) add(h.pinNr, `heater "${h.name}"`);
  const problems: string[] = [];
  for (const [pin, names] of used) {
    if (names.length > 1) problems.push(`GPIO ${pin} used by ${names.join(" and ")}`);
    if (pin >= 6 && pin <= 11) problems.push(`GPIO ${pin} (${names.join(", ")}) is reserved for flash`);
    if (pin > 39) problems.push(`GPIO ${pin} (${names.join(", ")}) does not exist`);
  }
  for (const f of OUTPUT_PIN_FIELDS) {
    const p = Number(sys[f]);
    if (p >= 34 && p <= 39) problems.push(`GPIO ${p} (${f}) is input only`);
  }
  for (const h of heaters) {
    const p = Number(h.pinNr);
    if (p >= 34 && p <= 39) problems.push(`GPIO ${p} (heater "${h.name}") is input only`);
  }
  return problems;
};

// ------------------------------------------------------------------ Befehle
const handle = (cmd: string, data: Json): Json => {
  simulate();
  if (run.active && blockedWhileRunning.includes(cmd)) {
    return fail("RUNNING", "Not possible while a program is running. Stop the program first.");
  }
  const t = now();
  const expectedStepMismatch = () => {
    if (data != null && data.expectedStep != null) {
      if (!isNum(data.expectedStep)) return fail("INVALID", "expectedStep must be a number");
      const cur = currentStepInfo();
      if (!cur || cur.index !== data.expectedStep) {
        return fail("STEP_CHANGED", `Current step is ${cur ? cur.index : "none"}, not ${data.expectedStep}`);
      }
    }
    return null;
  };

  switch (cmd) {
    case "Data":
      return ok(dataPacket(data?.lastDate));

    case "GetRunningSchedule":
      return ok({
        version: state.runningVersion,
        steps: run.steps.map((s) => ({
          temperature: s.temperature,
          time: s.time,
          extendIfNeeded: s.extendIfNeeded,
          allowBoost: s.allowBoost,
          cooling: s.cooling,
          mashStep: s.mashStep,
          name: s.name,
          hold: s.hold,
        })),
        notifications: run.notifications.map((n) => ({
          name: n.name,
          message: n.message,
          timeFromStart: n.timeFromStart,
          buzzer: n.buzzer,
          ref: n.ref,
          stepIndex: n.stepIndex,
          timePoint: n.timePoint,
          done: n.done,
        })),
      });

    case "Start": {
      if (run.active) return fail("ALREADY_RUNNING", "A program is already running, stop it first");
      if (state.resume) return fail("RESUME_PENDING", "A saved run can be resumed, resume or discard it first");
      const blocked = startBlocked();
      if (blocked) return blocked;
      const name = data?.selectedMashSchedule;
      if (name != null && name !== "" && typeof name !== "string") return fail("INVALID", "selectedMashSchedule must be a string");
      if (typeof name === "string" && name !== "") {
        const sched = schedules.find((s) => s.name === name);
        if (!sched) return fail("NOT_FOUND", `Schedule ${name} not found`);
        let startStep = 0;
        if (data?.startStep != null) {
          if (!isNum(data.startStep) || !Number.isInteger(data.startStep)) return fail("INVALID", "startStep must be an integer");
          if (data.startStep < 0 || data.startStep >= sched.steps.length) return fail("OUT_OF_RANGE", `startStep must be 0-${sched.steps.length - 1}`);
          startStep = data.startStep;
        }
        beginRun(sched, startStep, null);
      } else {
        if (state.overrideTemp == null) return fail("NO_TARGET", "No target temperature set (SetTemp)");
        beginRun(null, 0, null);
      }
      return ok();
    }

    case "Stop":
      if (run.active) brewEvent("stop", "Stopped", t);
      stopRun();
      state.overrideTemp = null;
      if (state.status === "Running" || state.status === "Finished") state.status = "Idle";
      return ok();

    case "Pause":
    case "Resume":
      if (!run.active || run.manual) return fail("NOT_RUNNING", "No schedule is running");
      if (run.paused !== (cmd === "Pause")) brewEvent(cmd === "Pause" ? "pause" : "resume", cmd === "Pause" ? "Paused" : "Resumed", t);
      run.paused = cmd === "Pause";
      state.runningVersion++;
      return ok();

    case "ExtendStep": {
      if (!run.active || run.manual || run.idx >= run.steps.length) return fail("NOT_RUNNING", "No schedule is running");
      const minutes = data?.minutes ?? 5;
      if (!isNum(minutes) || !Number.isInteger(minutes)) return fail("INVALID", "minutes must be an integer");
      if (minutes < 1 || minutes > 240) return fail("OUT_OF_RANGE", "minutes must be 1-240");
      const mismatch = expectedStepMismatch();
      if (mismatch) return mismatch;
      const delta = minutes * 60;
      const cur = run.steps[run.idx];
      shiftSteps(run.idx, delta);
      for (const n of run.notifications) {
        if (n.done || n.timePoint <= t) continue;
        // Bezug "Beginn der Haltezeit" der laufenden Rast bleibt, wenn die Haltezeit schon läuft
        if (n.ref === "stepStart" && n.stepIndex === cur.mashStep && cur.hold) continue;
        n.timePoint += delta;
      }
      state.runningVersion++;
      brewEvent("extend", `Step ${cur.mashStep + 1} extended by ${minutes} min`, t);
      return ok();
    }

    case "SkipStep": {
      if (!run.active || run.manual || run.idx >= run.steps.length) return fail("NOT_RUNNING", "No schedule is running");
      const mismatch = expectedStepMismatch();
      if (mismatch) return mismatch;
      const cur = run.steps[run.idx];
      let last = run.idx;
      while (last + 1 < run.steps.length && run.steps[last + 1].mashStep === cur.mashStep) last++;
      const restEnd = run.steps[last].time;
      const delta = restEnd - t;
      // Hinweise im übersprungenen Teil feuern sofort, alle späteren rücken nach vorn
      for (const n of run.notifications) {
        if (n.done) continue;
        if (n.timePoint <= restEnd) n.timePoint = Math.min(n.timePoint, t);
        else n.timePoint -= delta;
      }
      for (let j = last + 1; j < run.steps.length; j++) run.steps[j].time -= delta;
      run.idx = last + 1;
      run.awaiting = null;
      run.inOverTime = false;
      state.overrideTemp = null;
      brewEvent("skip", `Step ${cur.mashStep + 1} skipped: ${cur.name}`, t);
      fireDue(t);
      afterAdvance(cur.mashStep, t);
      state.runningVersion++;
      run.versionDirty = false;
      return ok();
    }

    case "Confirm": {
      if (!run.awaiting) return fail("NOT_WAITING", "No confirmation pending");
      if (data?.seq != null && data.seq !== run.awaiting.seq) return fail("NOT_WAITING", `Confirmation ${data.seq} is not pending (pending: ${run.awaiting.seq})`);
      const cur = run.steps[run.idx];
      const restTemp = run.schedule?.steps?.[cur.mashStep]?.temperature;
      if (run.awaiting.kind === "start" && cur.strike && isNum(restTemp) && state.kettle > restTemp - 2) {
        // Malz eingerührt: Maische kühlt unter die Rasttemperatur ab
        state.kettle = restTemp - 2;
      }
      brewEvent("confirm", `Confirmed: ${run.awaiting.name}`, t);
      run.awaiting = null;
      run.idx += 1;
      afterAdvance(cur.mashStep, t);
      state.runningVersion++;
      run.versionDirty = false;
      return ok();
    }

    case "AckNotification": {
      if (!isNum(data?.seq) || !Number.isInteger(data.seq) || data.seq < 0) return fail("INVALID", "seq must be a non-negative integer");
      state.notifyAckSeq = Math.max(state.notifyAckSeq, Math.min(data.seq, state.notifySeq));
      return ok();
    }

    case "AckFault":
      if (!state.faultAcked) brewEvent("fault", "Fault acknowledged", t);
      state.faultAcked = true;
      if (state.status === "Fault" || state.status === "Overtemperature") state.status = "Idle";
      return ok();

    case "ResumeRun": {
      if (!state.resume) return fail("INVALID", "No saved run to resume");
      const blocked = startBlocked();
      if (blocked) return blocked;
      const r = state.resume;
      if (r.schedule == null) {
        if (!isNum(r.manualTarget)) return fail("NO_TARGET", "Saved manual run has no target");
        state.overrideTemp = r.manualTarget;
        state.resume = null;
        beginRun(null, 0, null);
        return ok();
      }
      const sched = schedules.find((s) => s.name === r.schedule);
      if (!sched) return fail("NOT_FOUND", `Schedule ${r.schedule} not found`);
      if (r.stepIndex < 0 || r.stepIndex >= sched.steps.length) return fail("OUT_OF_RANGE", "Saved step does not exist anymore");
      state.resume = null;
      beginRun(sched, r.stepIndex, r.remainingSeconds);
      // wie die Firmware: Pause und übersteuerter Sollwert werden wiederhergestellt
      if (r.paused === true) run.paused = true;
      if (isNum(r.overrideTarget)) state.overrideTemp = r.overrideTarget;
      return ok();
    }

    case "DiscardRun":
      if (state.resume) brewEvent("discard", "Saved run discarded", t);
      state.resume = null;
      return ok();

    case "SetTemp": {
      const v = data?.targetTemp;
      if (v === null || v === undefined) {
        state.overrideTemp = null;
        if (run.manual || !run.active) state.target = 0;
        return ok();
      }
      if (!isNum(v)) return fail("INVALID", "targetTemp must be a number or null");
      if (!(v > 0 && v <= 110)) return fail("OUT_OF_RANGE", "Target temperature must be > 0 and <= 110 °C");
      state.overrideTemp = v;
      if (run.manual || !run.active) state.target = v;
      return ok();
    }

    case "SetOverrideOutput": {
      const v = data?.output;
      if (v === null || v === undefined) {
        state.overrideOutput = null;
        return ok();
      }
      if (!isNum(v)) return fail("INVALID", "output must be a number or null");
      if (v < 0 || v > 100) return fail("OUT_OF_RANGE", "output must be 0-100");
      state.overrideOutput = Math.round(v);
      return ok();
    }

    case "StartStir":
      if (!system.stirPin) return fail("INVALID", "Stir pin is not configured");
      state.stir = "Running";
      return ok();

    case "StopStir":
      state.stir = "Idle";
      return ok();

    case "GetBrewLog": {
      const { chunk, complete, from } = logChunk(data?.lastDate);
      const upTo = complete ? Number.POSITIVE_INFINITY : (chunk[chunk.length - 1]?.time ?? Number.POSITIVE_INFINITY);
      const events = state.brewLog.filter((e) => (from == null || e.time > from) && e.time <= upTo);
      return ok({ events, tempLog: chunk, logComplete: complete });
    }

    case "ClearLog":
      state.log = [];
      state.brewLog = [];
      lastLogTime = 0;
      return ok();

    case "GetMashSchedules":
      return ok(schedules);

    case "SaveMashSchedule":
    case "SetMashSchedule": {
      const v = validateSchedule(data);
      if ("error" in v) return v.error;
      const sched = v.schedule;
      if (cmd === "SetMashSchedule") sched.temporary = true;
      if (run.active && run.schedule?.name === sched.name) return fail("RUNNING", "The running schedule cannot be changed");
      const i = schedules.findIndex((s) => s.name === sched.name);
      if (i >= 0) schedules[i] = sched;
      else schedules.push(sched);
      return ok();
    }

    case "DeleteMashSchedule": {
      if (typeof data?.name !== "string") return fail("INVALID", "name expected");
      if (run.active && run.schedule?.name === data.name) return fail("RUNNING", "The running schedule cannot be deleted");
      const i = schedules.findIndex((s) => s.name === data.name);
      if (i < 0) return fail("NOT_FOUND", `Schedule ${data.name} not found`);
      schedules.splice(i, 1);
      return ok();
    }

    case "GetPIDSettings":
      return ok(pid);

    case "SavePIDSettings": {
      if (data == null || typeof data !== "object") return fail("INVALID", "Settings object expected");
      for (const key of Object.keys(pid)) {
        if (data[key] === undefined) continue;
        if (!isNum(data[key])) return fail("INVALID", `${key} must be a number`);
        const range = pidRanges[key];
        if (range && (data[key] < range[0] || data[key] > range[1])) return fail("OUT_OF_RANGE", `${key} must be ${range[0]}-${range[1]}`);
        if (!range && data[key] < 0) return fail("OUT_OF_RANGE", `${key} must not be negative`);
      }
      // wie die Firmware: im Lauf sind Änderungen dieser Werte gesperrt (andere PID-Werte erlaubt)
      if (run.active) {
        for (const key of ["boilTemperature", "maxBoilMinutes", "maxRunHours", "maxOvertimeMinutes"]) {
          if (data[key] !== undefined && data[key] !== pid[key]) return fail("RUNNING", `${key} cannot be changed while a program is running`);
        }
      }
      for (const key of Object.keys(pid)) if (data[key] !== undefined) pid[key] = data[key];
      return ok();
    }

    case "GetTempSettings":
      return ok(sensors.map((s) => ({ ...s, lastTemp: r1((rawTemp() + s.compensateAbsolute) * s.compensateRelative), rawTemp: r2(rawTemp()) })));

    case "SaveTempSettings": {
      if (!Array.isArray(data)) return fail("INVALID", "Sensor list expected");
      for (const s of data) {
        if (s.compensateAbsolute !== undefined && (!isNum(s.compensateAbsolute) || Math.abs(s.compensateAbsolute) > 10)) return fail("OUT_OF_RANGE", "compensateAbsolute must be -10 to 10 K");
        if (s.compensateRelative !== undefined && (!isNum(s.compensateRelative) || s.compensateRelative < 0.8 || s.compensateRelative > 1.2)) return fail("OUT_OF_RANGE", "compensateRelative must be 0.8-1.2");
      }
      for (const s of data) {
        const existing = sensors.find((x) => x.id === s.id);
        if (existing)
          Object.assign(existing, {
            name: s.name ?? existing.name,
            color: s.color ?? existing.color,
            show: s.show ?? existing.show,
            useForControl: s.useForControl ?? existing.useForControl,
            compensateAbsolute: s.compensateAbsolute ?? existing.compensateAbsolute,
            compensateRelative: s.compensateRelative ?? existing.compensateRelative,
          });
      }
      return ok();
    }

    case "DetectTempSensors":
      return ok();

    case "GetHeaterSettings":
      return ok(heaters);

    case "SaveHeaterSettings": {
      if (!Array.isArray(data)) return fail("INVALID", "Heater list expected");
      for (const h of data) {
        if (!isNum(h.watt) || h.watt < 0 || h.watt > 10000) return fail("OUT_OF_RANGE", "watt must be 0-10000");
      }
      heaters.splice(0, heaters.length, ...data);
      return ok();
    }

    case "GetWifiSettings":
      return ok(wifi);

    case "SaveWifiSettings":
      Object.assign(wifi, data);
      return ok();

    case "ScanWifi":
      return ok([
        { ssid: "Heimnetz", rssi: -48, authMode: "WPA2_PSK" },
        { ssid: "Nachbar", rssi: -80, authMode: "WPA2_PSK" },
      ]);

    case "GetStackInfo":
      return ok({ stackFreeMin: { pidloop_task: 2900, controlloop_task: 2400, outputloop_task: 1800, http: 3100 }, heapFree: 98000, heapFreeMin: 61000 });

    case "GetSystemSettings":
      return ok({ ...system, apiPinSet: apiPin !== "", outputPolarityConfirmed, recoveryAvailable: false });

    case "SaveSystemSettings": {
      if (data == null || typeof data !== "object") return fail("INVALID", "Settings object expected");
      let newPin = apiPin;
      if (data.apiPin !== undefined && data.apiPin !== "********") {
        if (data.apiPin === "") newPin = "";
        else if (typeof data.apiPin === "string" && /^\d{4,8}$/.test(data.apiPin)) newPin = data.apiPin;
        else return fail("INVALID", "apiPin must be 4-8 digits");
      }
      const merged = { ...system };
      for (const key of Object.keys(data)) {
        if (["apiPin", "apiPinSet", "outputPolarityConfirmed", "recoveryAvailable", "confirmOutputPolarity"].includes(key)) continue;
        // wie die Firmware: invertOutputs nur zusammen mit "confirmOutputPolarity": true übernehmen
        if (key === "invertOutputs" && data.confirmOutputPolarity !== true) continue;
        merged[key] = data[key];
      }
      const problems = pinProblems(merged);
      if (problems.length) return fail("INVALID", `Invalid pins: ${problems.join("; ")}`);
      Object.assign(system, merged);
      apiPin = newPin;
      if (typeof data.invertOutputs === "boolean" && data.confirmOutputPolarity === true) outputPolarityConfirmed = true;
      return ok();
    }

    case "Reboot":
    case "FactoryReset":
    case "BootIntoRecovery":
      return ok();

    default:
      return fail("INVALID", `Unknown command ${String(cmd)}`);
  }
};

// ------------------------------------------------------------------ PIN und requestId
let wrongPins = 0;
let pinLockedUntil = 0; // echte Millisekunden (Sperre läuft nicht im Zeitraffer)
const pinCheck = (cmd: string, header: string | undefined): Json | null => {
  if (apiPin === "" || PIN_FREE.has(cmd)) return null;
  const ms = Date.now();
  if (pinLockedUntil > ms) return fail("PIN_LOCKED", `Too many wrong PINs, try again in ${Math.ceil((pinLockedUntil - ms) / 1000)} s`);
  if (!header) return fail("PIN_REQUIRED", "PIN required");
  if (header !== apiPin) {
    wrongPins += 1;
    if (wrongPins >= 5) {
      wrongPins = 0;
      pinLockedUntil = ms + 60_000;
      return fail("PIN_LOCKED", "Too many wrong PINs, try again in 60 s");
    }
    return fail("PIN_REQUIRED", "Wrong PIN");
  }
  wrongPins = 0;
  return null;
};

const requestCache: { id: string; response: Json }[] = [];

const process_ = (parsed: Json, pinHeader: string | undefined): Json => {
  const cmd = typeof parsed?.command === "string" ? parsed.command : "";
  if (!cmd) return fail("INVALID", "command missing");
  const requestId = parsed.requestId;
  if (requestId != null && (typeof requestId !== "string" || requestId.length === 0 || requestId.length > 40)) {
    return fail("INVALID", "requestId must be a string of 1-40 chars");
  }
  const pinFail = pinCheck(cmd, pinHeader);
  if (pinFail) return pinFail;
  if (typeof requestId === "string" && !READ_ONLY.has(cmd)) {
    const hit = requestCache.find((e) => e.id === requestId);
    if (hit) return hit.response; // Wiederholung: gespeicherte Antwort, nicht erneut ausführen
    const response = handle(cmd, parsed.data);
    requestCache.push({ id: requestId, response });
    if (requestCache.length > REQUEST_CACHE) requestCache.shift();
    return response;
  }
  return handle(cmd, parsed.data);
};

export default function mockApi(): Plugin {
  return {
    name: "brew-engine-mock-api",
    apply: "serve",
    configureServer(server) {
      // Regelung läuft auch ohne Abfragen weiter (Hinweise, Schrittwechsel, Fehler)
      const timer = setInterval(simulate, 250);
      timer.unref?.();
      server.httpServer?.on("close", () => clearInterval(timer));
      console.log(`[mock] Brew-Engine-Simulation aktiv (speed ${speed}${faultMode ? `, fault ${faultMode}` : ""}${resumeMode ? ", resume" : ""}${apiPin ? ", PIN" : ""}${defaultApMode ? ", default AP" : ""})`);

      const mw: Connect.NextHandleFunction = (req, res, next) => {
        if (req.url !== "/api" || req.method !== "POST") {
          next();
          return;
        }
        let body = "";
        req.on("data", (c) => {
          body += c;
          if (body.length > 64 * 1024) req.destroy();
        });
        req.on("end", () => {
          let result: Json;
          let status = 200;
          const contentType = String(req.headers["content-type"] ?? "");
          if (!contentType.toLowerCase().startsWith("application/json")) {
            result = fail("INVALID", "Content-Type application/json required");
            status = 415;
          } else {
            try {
              const parsed = JSON.parse(body || "{}");
              const pinHeader = req.headers["x-brew-pin"];
              result = process_(parsed, Array.isArray(pinHeader) ? pinHeader[0] : pinHeader);
            } catch (e: any) {
              result = fail("INVALID", `Invalid request: ${e?.message ?? e}`);
            }
            if (result?.code === "PIN_REQUIRED") status = 401;
            if (result?.code === "PIN_LOCKED") status = 403;
          }
          res.statusCode = status;
          res.setHeader("Content-Type", "application/json");
          res.end(JSON.stringify(result));
        });
      };
      server.middlewares.use(mw);
    },
  };
}
