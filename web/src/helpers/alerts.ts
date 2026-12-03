// Ton- und Sprachausgabe für fällige Hinweise (früher nur auf der Steuerungsseite)
import type { IClientSettings } from "@/interfaces/IClientSettings";

let audioCtx: AudioContext | null = null;
let voice: SpeechSynthesisVoice | null = null;

// Browser erlauben Audio erst nach einer Benutzeraktion: beim ersten Klick entsperren und wiederverwenden
export const unlockAudio = () => {
  try {
    if (audioCtx == null) {
      audioCtx = new AudioContext();
    }
    if (audioCtx.state === "suspended") {
      audioCtx.resume();
    }
  } catch {
    audioCtx = null;
  }
};

export const beep = (volume: number, count = 2) => {
  unlockAudio();
  if (audioCtx == null) {
    return;
  }
  for (let i = 0; i < count; i++) {
    const t = audioCtx.currentTime + i * 0.25;
    const osc = audioCtx.createOscillator();
    const gain = audioCtx.createGain();
    gain.gain.value = volume;
    gain.connect(audioCtx.destination);
    osc.type = "square";
    osc.frequency.setValueAtTime(2000, t);
    osc.connect(gain);
    osc.start(t);
    osc.stop(t + 0.1);
  }
};

export const speak = (message: string, s: IClientSettings) => {
  if (s.voiceUri == null || !("speechSynthesis" in window)) {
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

export const alertUser = (message: string, s: IClientSettings) => {
  if (s.beepEnabled) {
    beep(s.beepVolume);
  }
  if (s.speechEnabled) {
    window.setTimeout(() => speak(message, s), s.beepEnabled ? 1200 : 0);
  }
  // Handy: kurz vibrieren, falls unterstützt
  try {
    navigator.vibrate?.([200, 100, 200]);
  } catch {
    /* nicht unterstützt */
  }
};

// einmalig an die erste Benutzerinteraktion hängen
export const installAudioUnlock = () => {
  const handler = () => {
    unlockAudio();
    window.removeEventListener("pointerdown", handler);
    window.removeEventListener("keydown", handler);
  };
  window.addEventListener("pointerdown", handler);
  window.addEventListener("keydown", handler);
};
