/*
 * Ton-, Vibrations- und Sprachausgabe für Hinweise und Alarme.
 *
 * Früher: einmal 2×100 ms beim Wechsel des nächsten Hinweises – leicht zu überhören, und nach dem
 * Neuladen der Seite stumm, ohne dass man es merkte. Jetzt:
 *  - deutliches Muster, das wiederholt wird, solange ein unquittiertes Ereignis offen ist,
 *  - der Zustand des Audiosystems ist beobachtbar (audioState): ist er "suspended", zeigt die
 *    Oberfläche "Ton aus – zum Aktivieren tippen" an.
 */
import type { IClientSettings } from "@/interfaces/IClientSettings";
import { ref } from "vue";

let audioCtx: AudioContext | null = null;
let voice: SpeechSynthesisVoice | null = null;

// "running": Ton möglich; "suspended": Browser sperrt Ton bis zur nächsten Berührung; "unavailable": kein Web Audio
export const audioState = ref<"running" | "suspended" | "unavailable">("suspended");

const updateState = () => {
  if (audioCtx == null) {
    audioState.value = "unavailable";
    return;
  }
  audioState.value = audioCtx.state === "running" ? "running" : "suspended";
};

const ensureContext = (): AudioContext | null => {
  if (audioCtx != null) {
    return audioCtx;
  }
  try {
    const Ctor: typeof AudioContext | undefined = window.AudioContext ?? (window as any).webkitAudioContext;
    if (Ctor == null) {
      audioState.value = "unavailable";
      return null;
    }
    audioCtx = new Ctor();
    audioCtx.addEventListener("statechange", updateState);
  } catch {
    audioCtx = null;
  }
  updateState();
  return audioCtx;
};

// Browser erlauben Audio erst nach einer Benutzeraktion: bei jeder Berührung prüfen und ggf. entsperren
export const unlockAudio = () => {
  const ctx = ensureContext();
  if (ctx == null) {
    return;
  }
  if (ctx.state !== "running") {
    ctx
      .resume()
      .then(updateState)
      .catch(() => updateState());
  }
  updateState();
};

// einzelner Ton
const tone = (ctx: AudioContext, start: number, freq: number, duration: number, volume: number) => {
  const osc = ctx.createOscillator();
  const gain = ctx.createGain();
  osc.type = "square";
  osc.frequency.setValueAtTime(freq, start);
  // kurze Rampen gegen Knacken
  gain.gain.setValueAtTime(0.0001, start);
  gain.gain.exponentialRampToValueAtTime(Math.max(0.001, volume), start + 0.01);
  gain.gain.setValueAtTime(Math.max(0.001, volume), start + duration - 0.02);
  gain.gain.exponentialRampToValueAtTime(0.0001, start + duration);
  osc.connect(gain);
  gain.connect(ctx.destination);
  osc.start(start);
  osc.stop(start + duration + 0.01);
};

/*
 * Deutliches Muster (ca. 2 s): zweimal drei Töne hoch–tief–hoch, je 220 ms.
 * urgent: schneller und höher (Schutzabschaltung).
 */
export const playAlarmPattern = (volume: number, urgent = false) => {
  const ctx = ensureContext();
  if (ctx == null || ctx.state !== "running") {
    return false;
  }
  const v = Math.max(0.05, Math.min(1, volume));
  const seq = urgent ? [2600, 1900, 2600, 1900, 2600, 1900] : [2000, 1500, 2000];
  const len = urgent ? 0.16 : 0.22;
  const gap = urgent ? 0.06 : 0.08;
  let t = ctx.currentTime + 0.02;
  for (let rep = 0; rep < 2; rep++) {
    for (const f of seq) {
      tone(ctx, t, f, len, v);
      t += len + gap;
    }
    t += 0.35;
  }
  return true;
};

// kurzer Bestätigungston (z. B. Test)
export const beep = (volume: number, count = 2) => {
  const ctx = ensureContext();
  if (ctx == null || ctx.state !== "running") {
    return;
  }
  for (let i = 0; i < count; i++) {
    tone(ctx, ctx.currentTime + 0.02 + i * 0.3, 2000, 0.2, volume);
  }
};

export const vibrate = (urgent = false) => {
  try {
    navigator.vibrate?.(urgent ? [400, 150, 400, 150, 400] : [300, 120, 300]);
  } catch {
    /* nicht unterstützt */
  }
};

export const speak = (message: string, s: IClientSettings) => {
  if (s.voiceUri == null || !("speechSynthesis" in window) || !message) {
    return;
  }
  const synth = window.speechSynthesis;
  if (voice == null || voice.voiceURI !== s.voiceUri) {
    voice = synth.getVoices().find((v) => v.voiceURI === s.voiceUri) ?? null;
  }
  if (voice == null) {
    return;
  }
  const ssu = new SpeechSynthesisUtterance(message);
  ssu.voice = voice;
  ssu.pitch = 1;
  ssu.rate = s.speechRate;
  ssu.volume = s.speechVolume;
  synth.speak(ssu);
};

/*
 * Wiederholender Alarm: alle 8 s Muster + Vibration, solange active() true liefert.
 * Sprache nur beim ersten Auslösen je Ereignis (sonst redet das Handy alle 8 s).
 */
export interface IAlarmRequest {
  key: string; // wechselt je Ereignis
  text: string; // für Sprachausgabe
  urgent: boolean; // Schutzabschaltung: Ton immer, auch wenn Signalton abgeschaltet ist
}
const ALARM_INTERVAL_MS = 8000;
let alarmTimer: number | null = null;
let currentAlarm: IAlarmRequest | null = null;
let spokenKey: string | null = null;
let getSettings: () => IClientSettings = () => ({
  beepEnabled: true,
  beepVolume: 0.7,
  speechEnabled: false,
  speechVolume: 0.5,
  speechRate: 0.7,
  voiceUri: null,
  darkMode: true,
  keepAwake: false,
});

const ring = () => {
  const a = currentAlarm;
  if (a == null) {
    return;
  }
  const s = getSettings();
  if (s.beepEnabled || a.urgent) {
    // Alarm mindestens mit 60 % Lautstärke, damit er neben dem Kessel hörbar ist
    playAlarmPattern(Math.max(s.beepVolume, a.urgent ? 0.8 : 0.6), a.urgent);
  }
  vibrate(a.urgent);
  if (s.speechEnabled && spokenKey !== a.key) {
    spokenKey = a.key;
    window.setTimeout(() => speak(a.text, s), 2200);
  }
};

export const setAlarmSettingsSource = (fn: () => IClientSettings) => {
  getSettings = fn;
};

// Alarm setzen (null = aus). Gleicher key: läuft weiter, ohne neu zu starten.
export const setAlarm = (a: IAlarmRequest | null) => {
  if (a == null) {
    currentAlarm = null;
    if (alarmTimer != null) {
      window.clearInterval(alarmTimer);
      alarmTimer = null;
    }
    return;
  }
  const changed = currentAlarm?.key !== a.key || currentAlarm?.urgent !== a.urgent;
  currentAlarm = a;
  if (changed) {
    if (alarmTimer != null) {
      window.clearInterval(alarmTimer);
    }
    ring();
    alarmTimer = window.setInterval(ring, ALARM_INTERVAL_MS);
  }
};

// Ton ist gesperrt: sobald er wieder geht, sofort einmal klingeln (nicht 8 s warten)
export const ringNow = () => ring();

// dauerhaft an Benutzerinteraktionen hängen: Ton kann z. B. nach Unterbrechung (iOS) wieder gesperrt werden
export const installAudioUnlock = () => {
  ensureContext();
  const handler = () => {
    const wasLocked = audioState.value !== "running";
    unlockAudio();
    if (wasLocked && currentAlarm != null) {
      window.setTimeout(ring, 150);
    }
  };
  window.addEventListener("pointerdown", handler, { passive: true });
  window.addEventListener("keydown", handler);
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden) {
      updateState();
    }
  });
};
