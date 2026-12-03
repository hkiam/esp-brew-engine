/*
 * Gemeinsame Befehle und Anzeigelogik für Cockpit (Control), Kesselansicht (Kettle) und die
 * globalen Dialoge im Layout.
 *
 * Sicherheitsregeln:
 *  - Kein Befehl wird implizit gesendet; Stop/Überspringen/Quittieren/Verwerfen nur mit Rückfrage.
 *  - Ein Befehl gleichzeitig (busy ist global), kein Doppelklick. busy zählt die laufenden Befehle:
 *    ein erzwungener Befehl (force), der fertig wird, gibt die Sperre nicht frei, solange noch ein
 *    anderer Befehl unterwegs ist.
 *  - Stop wird NIE durch andere Befehle gesperrt (force); nur ein eigener Merker (stopping) verhindert
 *    einen doppelten Stop durch Doppeltipp.
 *  - Ändernde Befehle tragen eine requestId (webConn); bei unklarem Ergebnis wird sofort neu gepollt
 *    und "Ergebnis unklar – Status wird geprüft" gemeldet statt "Fehler".
 *  - Überspringen/Verlängern senden expectedStep: hat die Rast inzwischen gewechselt, lehnt die
 *    Engine ab (STEP_CHANGED), statt die falsche Rast zu treffen.
 */
import BoostStatus from "@/enums/BoostStatus";
import { apiErrorText } from "@/helpers/apiErrors";
import { askConfirm } from "@/helpers/confirm";
import { toast } from "@/helpers/toast";
import type WebConn from "@/helpers/webConn";
import { connectionOk } from "@/helpers/webConn";
import type { IApiResult } from "@/interfaces/IApiResult";
import { useAppStore } from "@/store/app";
import { useLiveStore } from "@/store/live";
import { computed, inject, ref } from "vue";
import { useI18n } from "vue-i18n";

// Anzahl laufender Befehle (nicht nur ein Merker: siehe force in send)
const inFlight = ref(0);
const busy = computed(() => inFlight.value > 0);
// Stop läuft gerade (nur gegen Doppeltipp; sperrt keine anderen Befehle und wird von nichts gesperrt)
const stopping = ref(false);

export const formatDuration = (seconds: number) => {
  const s = Math.max(0, Math.round(seconds));
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const sec = s % 60;
  const mm = String(m).padStart(2, "0");
  const ss = String(sec).padStart(2, "0");
  return h > 0 ? `${h}:${mm}:${ss}` : `${mm}:${ss}`;
};

export const formatTemp = (v: number | null | undefined) => (v == null || !Number.isFinite(v) ? "–" : v.toFixed(1));

export const useBrewCommands = () => {
  const { t, te } = useI18n({ useScope: "global" });
  const webConn = inject<WebConn>("webConn")!;
  const live = useLiveStore();

  const canCommand = computed(() => !busy.value && connectionOk.value && !live.stale);

  /*
   * Befehl senden. Fehler werden übersetzt gemeldet; bei Erfolg optional okText.
   * Liefert das Ergebnis (success false bei Fehler); pollt danach immer sofort.
   */
  const send = async (command: string, data: any = null, okText?: string, opts: { quiet?: boolean; force?: boolean } = {}): Promise<IApiResult> => {
    if (inFlight.value > 0 && !opts.force) {
      return { success: false, data: null, message: "busy", code: "BUSY" };
    }
    inFlight.value += 1;
    try {
      const r = await webConn.doPostRequest({ command, data });
      if (!r.success) {
        if (!opts.quiet) {
          const color = r.code === "UNCERTAIN" || r.code === "STEP_CHANGED" ? "warning" : "error";
          toast(apiErrorText(t, te, r, "control.command_failed"), color);
        }
        return r;
      }
      if (okText) {
        toast(okText);
      }
      return r;
    } finally {
      inFlight.value = Math.max(0, inFlight.value - 1);
      live.pollNow();
    }
  };

  const stopProgram = async () => {
    if (stopping.value) {
      return;
    }
    const ok = await askConfirm({
      title: t("control.stop_title"),
      text: t("control.confirm_stop"),
      action: t("control.stop_action"),
      color: "error",
    });
    if (ok && !stopping.value) {
      // Stop wartet nie auf andere Befehle (force) und braucht nie eine PIN
      stopping.value = true;
      try {
        await send("Stop", null, t("control.stopped"), { force: true });
      } finally {
        stopping.value = false;
      }
    }
  };

  const skipStep = async () => {
    // Rast zum Zeitpunkt des Öffnens merken
    const expectedStep = live.currentStep?.index;
    const name = live.currentStep?.name || t("control.this_step");
    const ok = await askConfirm({
      title: t("control.skip_step"),
      text: t("control.confirm_skip", { name }),
      action: t("control.skip_action"),
      color: "warning",
    });
    if (ok) {
      await send("SkipStep", expectedStep == null ? {} : { expectedStep });
    }
  };

  const extendStep = async (minutes: number) => {
    const expectedStep = live.currentStep?.index;
    const data: Record<string, number> = { minutes };
    if (expectedStep != null) {
      data.expectedStep = expectedStep;
    }
    await send("ExtendStep", data, t("control.extended", { min: minutes }));
  };

  /*
   * Pause/Fortsetzen: der Befehl richtet sich nach der Beschriftung, die beim Tippen angezeigt war
   * (data-paused am Knopf bzw. übergebener Wert), nicht nach dem Live-Zustand beim Senden.
   * Hat sich der Zustand inzwischen geändert, wird nichts gesendet, sondern neu gepollt.
   */
  const pauseResume = async (shown: boolean | Event) => {
    let shownPaused: boolean | null = null;
    if (typeof shown === "boolean") {
      shownPaused = shown;
    } else {
      const v = (shown?.currentTarget as HTMLElement | null)?.dataset?.paused;
      shownPaused = v === "true" ? true : v === "false" ? false : null;
    }
    if (shownPaused == null) {
      return;
    }
    if (shownPaused !== live.paused) {
      // Anzeige war veraltet: lieber nichts senden als das Gegenteil des Gemeinten
      toast(t("control.state_changed_retry"), "warning");
      live.pollNow();
      return;
    }
    await send(shownPaused ? "Resume" : "Pause");
  };

  // Wartende Bestätigung (Malz zugegeben, Läutern fertig …) bestätigen und das Ereignis quittieren
  const confirmStep = async (seq?: number) => {
    const s = seq ?? live.awaitingConfirm?.seq;
    const r = await send("Confirm", s == null ? {} : { seq: s }, t("control.confirmed"));
    // AckNotification wirkt kumulativ (alle bis seq): nur quittieren, wenn davor nichts Ungesehenes
    // offen ist – sonst bleibt das Ereignis in der Warteschlange und wird dort mit "Erledigt" geschlossen
    const olderOpen = live.pendingEvents.some((e) => s != null && e.seq < s);
    if (r.success && s != null && s > live.notifyAckSeq && !olderOpen) {
      await send("AckNotification", { seq: s }, undefined, { quiet: true });
    }
    return r.success;
  };

  const ackNotification = (seq: number) => send("AckNotification", { seq }, undefined, { quiet: false });

  const ackFault = async () => {
    const ok = await askConfirm({
      title: t("fault.ack_title"),
      text: t("fault.ack_text"),
      action: t("fault.ack_action"),
      color: "error",
    });
    if (ok) {
      const r = await send("AckFault", null, t("fault.acked"));
      return r.success;
    }
    return false;
  };

  return { busy, stopping, canCommand, send, stopProgram, skipStep, extendStep, pauseResume, confirmStep, ackNotification, ackFault };
};

// Kurzbezeichnungen und Phasen für Kopfzeile, Cockpit und Kesselansicht
export const useBrewDisplay = () => {
  const { t, te } = useI18n({ useScope: "global" });
  const live = useLiveStore();
  const appStore = useAppStore();

  const unit = computed(() => appStore.tempUnit);
  const effectiveTarget = computed(() => live.manualOverrideTemperature ?? live.targetTemperature ?? null);

  // Uhrzeit (hh:mm) eines Zeitpunkts der Steuerungsuhr in Browserzeit
  const formatClock = (epochSeconds: number, withSeconds = false) => new Date(epochSeconds * 1000 - live.serverOffsetMs).toLocaleTimeString([], withSeconds ? { hour: "2-digit", minute: "2-digit", second: "2-digit" } : { hour: "2-digit", minute: "2-digit" });

  const faultCodeText = (code: string | null | undefined, fallback?: string | null) => {
    if (code && te(`fault.codes.${code}`)) {
      return t(`fault.codes.${code}`);
    }
    return fallback || t("fault.codes.OTHER");
  };
  const faultText = computed(() => faultCodeText(live.faultCode, live.fault));

  // Phase für die große Anzeige: Störung / Wartet / Pause / Kochen / Halten / Aufheizen
  const phase = computed<"fault" | "sensor" | "confirm" | "paused" | "boil" | "hold" | "ramp" | "manual" | "idle" | "finished" | "resumable">(() => {
    if (live.faultOpen || live.status === "Fault" || live.status === "Overtemperature") {
      return "fault";
    }
    if (live.sensorFault && live.running) {
      return "sensor";
    }
    if (!live.running) {
      if (live.status === "Resumable") {
        return "resumable";
      }
      return live.status === "Finished" ? "finished" : "idle";
    }
    if (live.waitingConfirm) {
      return "confirm";
    }
    if (live.paused) {
      return "paused";
    }
    if (live.boiling) {
      return "boil";
    }
    if (live.currentStep == null) {
      return "manual";
    }
    return live.currentStep.phase === "hold" || (live.currentStep.phase == null && live.currentStep.hold) ? "hold" : "ramp";
  });

  // ausführlichere Phase (Cockpit)
  const phaseLabel = computed(() => {
    switch (phase.value) {
      case "fault":
        return t("control.phase_fault");
      case "sensor":
        return t("control.phase_sensor_hold");
      case "confirm":
        return t("control.phase_confirm");
      case "paused":
        return t("control.phase_paused");
      default:
        break;
    }
    if (!live.running) {
      return "";
    }
    if (live.heatWaitPump) {
      return t("control.heat_wait_pump");
    }
    if (live.inOverTime) {
      return t("control.phase_overtime");
    }
    if (live.boostStatus === BoostStatus.Boost) {
      return t("control.phase_boost");
    }
    if (live.boostStatus === BoostStatus.Rest) {
      return t("control.phase_boost_rest");
    }
    if (phase.value === "boil") {
      return t("control.boil_mode");
    }
    if (phase.value === "manual") {
      return t("control.phase_manual");
    }
    return phase.value === "hold" ? t("control.phase_hold") : t("control.phase_ramp");
  });

  // kurzer Zustand (Kopfzeile, Status-Chip)
  const statusLabel = computed(() => {
    if (live.faultOpen) {
      return t("control.status_fault");
    }
    if (live.status === "Overtemperature") {
      return t("control.status_overtemperature");
    }
    if (live.status === "Fault") {
      return t("control.status_fault");
    }
    if (live.sensorFault) {
      return t("control.sensor_short");
    }
    if (live.running && live.waitingConfirm) {
      return t("control.status_confirm");
    }
    if (live.paused) {
      return t("control.pause");
    }
    if (!live.running && live.configFault) {
      return t("control.status_config");
    }
    const key = `control.status_${(live.status ?? "").toLowerCase()}`;
    return te(key) ? t(key) : live.status || "–";
  });

  /*
   * Aufheizprognose (grobe Schätzung): erwartete Rate bei 100 % × aktuelle Leistung.
   * Nur bei Ist < Soll, laufendem Programm und nennenswerter Rate.
   */
  const heatEta = computed<{ at: number; minutes: number } | null>(() => {
    const rate100 = live.expectedRateKPerMin;
    const target = effectiveTarget.value;
    const temp = live.temperature;
    const out = live.outputPercent;
    if (!live.running || live.stale || rate100 == null || rate100 <= 0 || target == null || temp == null || out == null || out <= 0) {
      return null;
    }
    const delta = target - temp;
    if (delta < 0.3) {
      return null;
    }
    const rate = rate100 * (out / 100);
    if (rate < 0.02) {
      return null;
    }
    const minutes = delta / rate;
    if (!Number.isFinite(minutes) || minutes > 24 * 60) {
      return null;
    }
    return { at: live.serverNow / 1000 + minutes * 60, minutes };
  });

  return { unit, effectiveTarget, formatClock, faultCodeText, faultText, phase, phaseLabel, statusLabel, heatEta };
};
