/*
 * Bildschirm anlassen (am Kessel soll das Handy nicht in den Sperrbildschirm gehen, sonst gibt es
 * keinen Ton und keine Anzeige).
 *  1. Screen Wake Lock API (navigator.wakeLock), wenn verfügbar. Der Browser gibt die Sperre beim
 *     Verbergen der Seite frei; beim Zurückkehren wird sie neu angefordert.
 *  2. Sonst Rückfall nach dem NoSleep-Prinzip: ein stummes, inline abgespieltes Video in Schleife.
 *     Als Quelle dient canvas.captureStream() (keine Videodatei nötig, läuft offline im AP-Modus).
 * Fehler werden still behandelt; der Zustand wird ehrlich angezeigt (state).
 */
import { ref } from "vue";

export type WakeState = "off" | "active" | "fallback" | "unsupported" | "failed";
export const wakeState = ref<WakeState>("off");

let wanted = false;
let sentinel: any = null;
let video: HTMLVideoElement | null = null;
let canvasTimer: number | null = null;
let listenersInstalled = false;

const stopVideo = () => {
  if (canvasTimer != null) {
    window.clearInterval(canvasTimer);
    canvasTimer = null;
  }
  if (video != null) {
    try {
      video.pause();
      const stream = video.srcObject as MediaStream | null;
      stream?.getTracks().forEach((tr) => tr.stop());
      video.srcObject = null;
      video.remove();
    } catch {
      /* ignorieren */
    }
    video = null;
  }
};

const startVideo = async (): Promise<boolean> => {
  if (video != null && !video.paused) {
    return true;
  }
  stopVideo();
  try {
    const canvas = document.createElement("canvas");
    canvas.width = 2;
    canvas.height = 2;
    const ctx = canvas.getContext("2d");
    if (ctx == null || typeof (canvas as any).captureStream !== "function") {
      return false;
    }
    // Inhalt muss sich ändern, sonst liefert der Stream keine Frames und manche Browser pausieren
    let flip = false;
    const paint = () => {
      flip = !flip;
      ctx.fillStyle = flip ? "#000" : "#010101";
      ctx.fillRect(0, 0, 2, 2);
    };
    paint();
    canvasTimer = window.setInterval(paint, 1000);
    const stream: MediaStream = (canvas as any).captureStream(1);
    const v = document.createElement("video");
    v.muted = true;
    v.loop = true;
    v.setAttribute("muted", "");
    v.setAttribute("playsinline", "");
    v.setAttribute("webkit-playsinline", "");
    v.setAttribute("aria-hidden", "true");
    v.style.cssText = "position:fixed;width:1px;height:1px;opacity:0.01;pointer-events:none;left:0;bottom:0;";
    v.srcObject = stream;
    document.body.appendChild(v);
    video = v;
    await v.play();
    return true;
  } catch {
    stopVideo();
    return false;
  }
};

const acquire = async () => {
  if (!wanted) {
    return;
  }
  const wl = (navigator as any).wakeLock;
  if (wl != null && typeof wl.request === "function") {
    try {
      if (sentinel == null || sentinel.released) {
        sentinel = await wl.request("screen");
        sentinel.addEventListener?.("release", () => {
          // freigegeben (Seite verborgen, Akku-Sparmodus …): Zustand ehrlich anzeigen
          if (wanted && wakeState.value === "active") {
            wakeState.value = document.hidden ? "active" : "failed";
          }
        });
      }
      stopVideo();
      wakeState.value = "active";
      return;
    } catch {
      sentinel = null;
      /* z. B. nicht sichtbar oder per Richtlinie gesperrt -> Rückfall versuchen */
    }
  }
  if (await startVideo()) {
    wakeState.value = "fallback";
    return;
  }
  wakeState.value = wl == null && typeof (document.createElement("canvas") as any).captureStream !== "function" ? "unsupported" : "failed";
};

const installListeners = () => {
  if (listenersInstalled) {
    return;
  }
  listenersInstalled = true;
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden && wanted) {
      acquire();
    }
  });
  // Video-Rückfall braucht oft eine Benutzeraktion: bei Fehlschlag beim nächsten Tippen erneut versuchen
  window.addEventListener(
    "pointerdown",
    () => {
      if (wanted && (wakeState.value === "failed" || (wakeState.value === "fallback" && video?.paused))) {
        acquire();
      }
    },
    { passive: true },
  );
};

export const setKeepAwake = async (on: boolean) => {
  wanted = on;
  installListeners();
  if (on) {
    await acquire();
    return;
  }
  try {
    await sentinel?.release?.();
  } catch {
    /* ignorieren */
  }
  sentinel = null;
  stopVideo();
  wakeState.value = "off";
};
