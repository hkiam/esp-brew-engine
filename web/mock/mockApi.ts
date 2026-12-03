/*
 * Mock der ESP-Brew-Engine-API für die UI-Entwicklung (nur Dev-Server, nicht im Build).
 *
 *   MOCK=1 yarn dev            -> simulierte Engine mit Kesselmodell
 *   MOCK_SPEED=20 MOCK=1 ...   -> Zeitraffer (Faktor)
 *   MOCK_FAULT=sensor|overtemp -> Fehlerzustände zum Testen
 *
 * Das Kesselmodell ist grob (25 l, 3 kW, Verluste proportional zur Temperaturdifferenz), es dient
 * nur dazu, dass Kurven, Countdown und Schrittwechsel realistisch aussehen.
 */
import type { Connect, Plugin } from "vite";

type Json = any;

const speed = Number(process.env.MOCK_SPEED ?? "1") || 1;
const faultMode = process.env.MOCK_FAULT ?? "";

const t0 = Date.now();
const now = () => Math.floor((t0 + (Date.now() - t0) * speed) / 1000);

const schedules: Json[] = [
  {
    name: "Pils (Stufenmaische)",
    boil: false,
    temporary: false,
    steps: [
      { index: 0, name: "Einmaischen", temperature: 57, stepTime: 0, time: 10, extendStepTimeIfNeeded: true, allowBoost: false },
      { index: 1, name: "Maltoserast", temperature: 63, stepTime: 6, time: 40, extendStepTimeIfNeeded: true, allowBoost: false },
      { index: 2, name: "Verzuckerung", temperature: 72, stepTime: 9, time: 20, extendStepTimeIfNeeded: true, allowBoost: false },
      { index: 3, name: "Abmaischen", temperature: 78, stepTime: 6, time: 5, extendStepTimeIfNeeded: true, allowBoost: false },
    ],
    notifications: [
      { name: "Malz einrühren", message: "Malz langsam einrühren und Rührwerk starten.", timeFromStart: 2, buzzer: true, timePoint: 0 },
      { name: "Jodprobe", message: "Jodprobe machen.", timeFromStart: 75, buzzer: true, timePoint: 0 },
    ],
  },
  {
    name: "Kochen 70 min",
    boil: true,
    temporary: false,
    steps: [{ index: 0, name: "Kochen", temperature: 100, stepTime: 0, time: 70, extendStepTimeIfNeeded: true, allowBoost: true }],
    notifications: [
      { name: "Bitterhopfen", message: "Bitterhopfen geben.", timeFromStart: 10, buzzer: true, timePoint: 0 },
      { name: "Aromahopfen", message: "Aromahopfen geben.", timeFromStart: 65, buzzer: true, timePoint: 0 },
    ],
  },
];

const state = {
  temp: faultMode === "sensor" ? 0 : 18.4,
  target: 0,
  output: 0,
  status: "Idle",
  running: false,
  paused: false,
  schedule: null as string | null,
  steps: [] as Json[],
  notifications: [] as Json[],
  runningVersion: 0,
  overrideTemp: null as number | null,
  overrideOutput: null as number | null,
  inOverTime: false,
  fault: faultMode === "overtemp" ? "Overtemperature" : (null as string | null),
  log: [] as { time: number; temp: number }[],
  stir: "Idle",
  lastSim: now(),
  pauseStart: 0,
};

const pid = { kP: 10, kI: 0.02, kD: 2, boilkP: 10, boilkI: 0.02, boilkD: 2, pidLoopTime: 10, stepInterval: 30, boostModeUntil: 85, boilTemperature: 100, boilPower: 85 };
const system: Json = {
  onewirePin: 17, displaySclPin: 22, displaySdaPin: 21, displayAddress: 39, stirPin: 18, stirButtonPin: 13, scheduleButtonPin: 14,
  nextScheduleButtonPin: 26, buzzerPin: 5, buzzerTime: 2, invertOutputs: false, mqttUri: "", temperatureScale: 0,
};
const sensors: Json[] = faultMode === "sensor" ? [] : [
  { id: "2882736110000012", name: "Kessel", color: "#ffa407", show: true, useForControl: true, connected: true, compensateAbsolute: 0, compensateRelative: 1, lastTemp: 18.4 },
];
const heaters: Json[] = [
  { id: 1, name: "Heizstab 1", preference: 1, pinNr: 32, watt: 1500, useForMash: true, useForBoil: true },
  { id: 2, name: "Heizstab 2", preference: 2, pinNr: 33, watt: 1500, useForMash: false, useForBoil: true },
];
const wifi = { ssid: "", password: "", enableAP: true, maxPower: 80 };

const currentStepIndex = () => {
  const t = now();
  let idx = -1;
  state.steps.forEach((s, i) => {
    if (s.time <= t) idx = i;
  });
  return idx;
};

const buildSteps = (sched: Json | null, startTarget: number) => {
  const start = now();
  const steps: Json[] = [];
  const notifs: Json[] = [];
  if (sched == null) {
    steps.push({ time: start, temperature: startTarget, extendIfNeeded: false, cooling: false, mashStepIndex: 0, name: "", hold: true });
    return { steps, notifs };
  }
  let t = start;
  let prevTemp = state.temp;
  sched.steps.forEach((s: Json, i: number) => {
    steps.push({ time: t, temperature: prevTemp, extendIfNeeded: false, cooling: s.temperature < prevTemp, mashStepIndex: i, name: s.name, hold: false });
    t += s.stepTime * 60;
    steps.push({ time: t, temperature: s.temperature, extendIfNeeded: s.extendStepTimeIfNeeded, cooling: false, mashStepIndex: i, name: s.name, hold: true });
    t += s.time * 60;
    prevTemp = s.temperature;
  });
  steps.push({ time: t, temperature: prevTemp, extendIfNeeded: false, cooling: false, mashStepIndex: sched.steps.length - 1, name: "", hold: true });
  sched.notifications.forEach((n: Json) => notifs.push({ ...n, timePoint: start + n.timeFromStart * 60, done: false }));
  return { steps, notifs };
};

const shiftFrom = (fromIdx: number, seconds: number) => {
  state.steps.forEach((s, i) => {
    if (i > fromIdx) s.time += seconds;
  });
  state.notifications.forEach((n) => {
    if (!n.done) n.timePoint += seconds;
  });
};

const simulate = () => {
  const t = now();
  let dt = t - state.lastSim;
  state.lastSim = t;
  while (dt > 0) {
    const step = Math.min(dt, 5);
    dt -= step;
    // Kesselmodell
    const powerW = 3000 * (state.output / 100);
    const lossW = 9 * (state.temp - 18);
    if (faultMode !== "sensor") {
      state.temp = Math.min(100.1, state.temp + ((powerW - lossW) * step) / (25 * 4186));
    }
  }

  if (state.running && !state.paused && faultMode !== "sensor") {
    const idx = currentStepIndex();
    const cur = state.steps[idx];
    const next = state.steps[idx + 1];
    // Sollwert linear zwischen Schritten
    let target = cur ? cur.temperature : 0;
    if (cur && next && !cur.hold) {
      const f = (t - cur.time) / Math.max(1, next.time - cur.time);
      target = cur.temperature + (next.temperature - cur.temperature) * Math.min(1, f);
    }
    if (state.overrideTemp != null) target = state.overrideTemp;
    state.target = Math.min(target, pid.boilTemperature);
    // Überzeit: am Ende einer Rampe warten, bis die Temperatur erreicht ist
    state.inOverTime = false;
    if (cur && next && !cur.hold && t >= next.time - 1 && state.temp < next.temperature - 0.5) {
      state.inOverTime = true;
      shiftFrom(idx, 5);
    }
    if (idx >= state.steps.length - 1) {
      state.running = false;
      state.status = "Finished";
      state.output = 0;
      state.target = 0;
    }
    // Hinweise
    state.notifications.forEach((n) => {
      if (!n.done && n.timePoint <= t) n.done = true;
    });
  }
  if (state.running && !state.paused) {
    const boil = state.target >= pid.boilTemperature - 0.05 && state.temp >= pid.boilTemperature - 1;
    let out = Math.round(Math.max(0, Math.min(100, (state.target - state.temp) * 25 + 8)));
    if (boil) out = pid.boilPower;
    if (state.overrideOutput != null) out = state.overrideOutput;
    if (faultMode === "sensor") out = 0;
    state.output = out;
  } else if (!state.running) {
    state.output = 0;
  } else {
    state.output = 0;
  }

  const last = state.log[state.log.length - 1];
  if (faultMode !== "sensor" && (last == null || (t - last.time >= 10 && Math.abs(last.temp - state.temp) >= 0.05))) {
    state.log.push({ time: t, temp: Math.round(state.temp * 100) / 100 });
    if (state.log.length > 5000) state.log.shift();
  }
};

const dataPacket = (lastDate: number | null) => {
  const t = now();
  const idx = currentStepIndex();
  let currentStep: Json = null;
  if (state.running && idx >= 0 && idx < state.steps.length - 1) {
    const cur = state.steps[idx];
    // Schrittende = Beginn des nächsten Schritts mit anderem mashStepIndex bzw. Programmende
    let end = state.steps[state.steps.length - 1].time;
    for (let i = idx + 1; i < state.steps.length; i++) {
      if (state.steps[i].mashStepIndex !== cur.mashStepIndex) {
        end = state.steps[i].time;
        break;
      }
    }
    const sched = schedules.find((s) => s.name === state.schedule);
    currentStep = {
      index: cur.mashStepIndex,
      count: sched ? sched.steps.length : 1,
      name: cur.name,
      hold: cur.hold,
      target: state.steps[cur.hold ? idx : idx + 1]?.temperature ?? cur.temperature,
      endTime: end,
      programEndTime: state.steps[state.steps.length - 1].time,
    };
  }
  const nextN = state.running ? state.notifications.filter((n) => !n.done).sort((a, b) => a.timePoint - b.timePoint)[0] : undefined;
  return {
    ble: { connections: 0, enabled: true, interactionCode: 0, phase: "manual", sessionActive: false, taskStackFreeMin: 3200 },
    boilTemp: pid.boilTemperature,
    boostStatus: 0,
    currentStep,
    fault: state.fault,
    inOverTime: state.inOverTime,
    lastLogDateTime: state.log.length ? state.log[state.log.length - 1].time : 0,
    manualOverrideOutput: state.overrideOutput,
    manualOverrideTargetTemp: state.overrideTemp,
    nextNotification: nextN ? { name: nextN.name, message: nextN.message, time: nextN.timePoint } : null,
    output: state.output,
    paused: state.paused,
    running: state.running,
    runningVersion: state.runningVersion,
    schedule: state.schedule,
    sensorFault: faultMode === "sensor",
    serverTime: t,
    status: state.status,
    stirStatus: state.stir,
    targetTemp: Math.round(state.target * 10) / 10,
    temp: faultMode === "sensor" ? 0 : Math.round(state.temp * 100) / 100,
    tempLog: lastDate == null ? state.log : state.log.filter((p) => p.time > lastDate),
    temps: sensors.length ? [{ sensor: sensors[0].id, temp: Math.round(state.temp * 100) / 100 }] : [],
  };
};

const ok = (data: Json = null) => ({ success: true, data, message: "" });
const err = (message: string) => ({ success: false, data: null, message });

const blockedWhileRunning = ["Reboot", "FactoryReset", "BootIntoRecovery", "DetectTempSensors", "SaveTempSettings", "SaveSystemSettings"];

const handle = (cmd: string, data: Json) => {
  simulate();
  if (state.running && blockedWhileRunning.includes(cmd)) {
    return err("Not possible while a program is running. Stop the program first.");
  }
  switch (cmd) {
    case "Data":
      return ok(dataPacket(data?.lastDate ?? null));
    case "GetRunningSchedule":
      return ok({ version: state.runningVersion, steps: state.steps, notifications: state.notifications });
    case "Start": {
      if (state.running) return err("A program is already running, stop it first");
      if (faultMode === "sensor") return err("No valid temperature reading");
      const sched = schedules.find((s) => s.name === data?.selectedMashSchedule) ?? null;
      const built = buildSteps(sched, state.target || 65);
      state.steps = built.steps;
      state.notifications = built.notifs;
      state.schedule = sched?.name ?? null;
      state.running = true;
      state.paused = false;
      state.fault = null;
      state.status = "Running";
      state.runningVersion++;
      state.log = [];
      return ok();
    }
    case "Stop":
      state.running = false;
      state.paused = false;
      state.status = "Idle";
      state.output = 0;
      state.target = 0;
      state.overrideOutput = null;
      state.overrideTemp = null;
      return ok();
    case "Pause":
      if (!state.running) return err("Not running");
      state.paused = true;
      state.pauseStart = now();
      return ok();
    case "Resume":
      if (state.paused) shiftFrom(currentStepIndex(), now() - state.pauseStart);
      state.paused = false;
      state.runningVersion++;
      return ok();
    case "ExtendStep":
      shiftFrom(currentStepIndex(), (data?.minutes ?? 5) * 60);
      state.runningVersion++;
      return ok();
    case "SkipStep": {
      const idx = currentStepIndex();
      const cur = state.steps[idx];
      let nextIdx = state.steps.length - 1;
      for (let i = idx + 1; i < state.steps.length; i++) {
        if (state.steps[i].mashStepIndex !== cur.mashStepIndex) {
          nextIdx = i;
          break;
        }
      }
      shiftFrom(idx, -(state.steps[nextIdx].time - now()));
      state.runningVersion++;
      return ok();
    }
    case "SetTemp":
      state.overrideTemp = data?.targetTemp ?? null;
      if (!state.running) state.target = data?.targetTemp ?? 0;
      return ok();
    case "SetOverrideOutput":
      state.overrideOutput = data?.output ?? null;
      return ok();
    case "StartStir":
      state.stir = "Running";
      return ok();
    case "StopStir":
      state.stir = "Idle";
      return ok();
    case "GetMashSchedules":
      return ok(schedules);
    case "SaveMashSchedule": {
      const i = schedules.findIndex((s) => s.name === data.name);
      if (i >= 0) schedules[i] = data;
      else schedules.push(data);
      return ok();
    }
    case "DeleteMashSchedule": {
      const i = schedules.findIndex((s) => s.name === data.name);
      if (i >= 0) schedules.splice(i, 1);
      return ok();
    }
    case "GetPIDSettings":
      return ok(pid);
    case "SavePIDSettings":
      Object.assign(pid, data);
      return ok();
    case "GetTempSettings":
      return ok(sensors.map((s) => ({ ...s, lastTemp: Math.round(state.temp * 100) / 100 })));
    case "SaveTempSettings":
      return ok();
    case "DetectTempSensors":
      return ok();
    case "GetHeaterSettings":
      return ok(heaters);
    case "SaveHeaterSettings":
      return ok();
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
    case "GetSystemSettings":
      return ok({ ...system, recoveryAvailable: false });
    case "SaveSystemSettings":
      Object.assign(system, data);
      return ok();
    default:
      return ok();
  }
};

export default function mockApi(): Plugin {
  return {
    name: "brew-engine-mock-api",
    configureServer(server) {
      const mw: Connect.NextHandleFunction = (req, res, next) => {
        if (req.url !== "/api" || req.method !== "POST") {
          next();
          return;
        }
        let body = "";
        req.on("data", (c) => {
          body += c;
        });
        req.on("end", () => {
          let result: Json;
          try {
            const parsed = JSON.parse(body || "{}");
            result = handle(parsed.command, parsed.data);
          } catch (e: any) {
            result = err(`Invalid request: ${e?.message ?? e}`);
          }
          res.setHeader("Content-Type", "application/json");
          res.end(JSON.stringify(result));
        });
      };
      server.middlewares.use(mw);
    },
  };
}
