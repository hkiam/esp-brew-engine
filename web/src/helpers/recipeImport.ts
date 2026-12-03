/*
 * Rezeptimport (BeerXML und Brewfather-JSON) in Maisch- und Kochplan.
 *
 * Ablauf: Datei -> neutrales Rohrezept (readBeerXmlRecipe / readBrewfatherRecipe) -> convertRecipe.
 * Die Umwandlung ist bewusst eine reine Funktion (ohne DOM, Store oder Vue), damit sie sich ohne
 * Browser prüfen lässt. Alles, was nicht übernommen oder verändert wird, landet mit Grund in
 * beer.notes und wird vor dem Übernehmen angezeigt – nichts verschwindet stillschweigend.
 *
 * Temperaturen: BeerXML und Brewfather speichern °C; im °F-Betrieb des Geräts wird umgerechnet.
 */
import ImportedBeer from "@/classes/ImportedBeer";
import { groupNotifications } from "@/helpers/grouping";
import { maxTargetFor } from "@/helpers/number";
import type { IImportedBeer } from "@/interfaces/IImportedBeer";
import { type IMashStep, defaultMashStep } from "@/interfaces/IMashStep";
import { type INotification, type NotificationRef, defaultNotification } from "@/interfaces/INotification";

type TFn = (key: string, named?: Record<string, unknown>) => string;

// verständlicher Importfehler (Text bereits übersetzt)
export class ImportError extends Error {}

// Grenzen der Firmware (validateSchedule)
export const IMPORT_MAX_MINUTES = 1440;
// Standard für Zucker/Extrakt ohne Zeitangabe: so viele Minuten vor Kochende zugeben
export const DEFAULT_BOIL_SUGAR_MINUTES = 10;

// ------------------------------------------------------------------ Rohrezept

export interface IRawAmount {
  value: number;
  // "g", "ml" oder die Einheit aus dem Rezept
  unit: string;
}

export interface IRawStep {
  name: string | null;
  type: string;
  tempC: number | null;
  holdMin: number;
  rampMin: number;
  // Einmaischtemperatur (Wasser) in °C, falls angegeben
  infuseTempC: number | null;
}

export interface IRawHop {
  name: string | null;
  amount: IRawAmount;
  use: string;
  timeMin: number;
  // Whirlpool-/Hopfenstopftemperatur in °C, falls angegeben
  tempC: number | null;
}

export interface IRawFermentable {
  name: string | null;
  amount: IRawAmount;
  type: string;
  addAfterBoil: boolean;
  recommendMash: boolean | null;
  // Brewfather: "Mash", "Boil", "Fermentation" … (BeerXML kennt das Feld nicht)
  use: string | null;
  // Minuten vor Kochende, falls im Rezept angegeben
  timeMin: number | null;
}

export interface IRawMisc {
  name: string | null;
  type: string | null;
  amount: IRawAmount;
  use: string;
  timeMin: number;
}

export interface IRawRecipe {
  name: string | null;
  boilTimeMin: number;
  boilTempC: number | null;
  steps: Array<IRawStep>;
  hops: Array<IRawHop>;
  fermentables: Array<IRawFermentable>;
  miscs: Array<IRawMisc>;
}

// ------------------------------------------------------------------ Hilfsfunktionen

const toNumber = (v: unknown): number | null => {
  if (typeof v === "number") {
    return Number.isFinite(v) ? v : null;
  }
  if (typeof v !== "string") {
    return null;
  }
  const n = Number.parseFloat(v.trim().replace(",", "."));
  return Number.isFinite(n) ? n : null;
};

const toText = (v: unknown): string | null => {
  if (typeof v === "string") {
    const s = v.trim();
    return s === "" ? null : s;
  }
  if (typeof v === "number" && Number.isFinite(v)) {
    return String(v);
  }
  return null;
};

const toBool = (v: unknown): boolean => v === true || (typeof v === "string" && v.trim().toLowerCase() === "true");

// Temperaturangabe mit optionaler Einheit ("75.5", "75,5 C", "168 °F") -> °C
export const parseTempWithUnitC = (v: unknown): number | null => {
  if (typeof v === "number") {
    return Number.isFinite(v) ? v : null;
  }
  if (typeof v !== "string") {
    return null;
  }
  const m = /-?\d+(?:[.,]\d+)?/.exec(v);
  if (m == null) {
    return null;
  }
  const n = Number.parseFloat(m[0].replace(",", "."));
  if (!Number.isFinite(n)) {
    return null;
  }
  return /°?\s*F\b/i.test(v.slice(m.index + m[0].length)) ? (n - 32) / 1.8 : n;
};

// Vergleichsschlüssel: klein, ohne Leer-/Bindezeichen ("Dry Hop" -> "dryhop")
const keyOf = (s: string | null | undefined): string => (s ?? "").toLowerCase().replace(/[\s_-]+/g, "");

const round1 = (n: number): number => Math.round(n * 10) / 10;

const formatAmount = (n: number): string => String(Math.round(n * 10) / 10);

const clampMinutes = (n: number): number => Math.min(IMPORT_MAX_MINUTES, Math.max(0, Math.round(n)));

// ------------------------------------------------------------------ BeerXML lesen

// minimale Element-Schnittstelle (DOM-Element im Browser; im Test ein einfacher Nachbau)
export interface IXmlElement {
  readonly tagName: string;
  readonly textContent: string | null;
  readonly children: ArrayLike<IXmlElement>;
  getElementsByTagName(name: string): ArrayLike<IXmlElement>;
}

// erstes Element mit diesem Namen; direkte Kinder haben Vorrang (z. B. NAME des Rezepts vs. NAME des Stils)
export const childElement = (parent: IXmlElement, tag: string): IXmlElement | null => {
  const direct = Array.from(parent.children).find((c) => c.tagName.toUpperCase() === tag);
  if (direct != null) {
    return direct;
  }
  const all = parent.getElementsByTagName(tag);
  return all.length > 0 ? all[0] : null;
};

export const childText = (parent: IXmlElement, tag: string): string | null => {
  const el = childElement(parent, tag);
  if (el == null || el.textContent == null) {
    return null;
  }
  return el.textContent.trim();
};

const childNumber = (parent: IXmlElement, tag: string): number | null => toNumber(childText(parent, tag));

const childElements = (parent: IXmlElement, listTag: string, itemTag: string): Array<IXmlElement> => {
  const list = childElement(parent, listTag);
  if (list == null) {
    return [];
  }
  return Array.from(list.getElementsByTagName(itemTag));
};

// BeerXML: Gewichte in kg, Volumen in l
const kgToGrams = (kg: number | null): IRawAmount => ({ value: Math.max(0, (kg ?? 0) * 1000), unit: "g" });

export const readBeerXmlRecipe = (recipe: IXmlElement): IRawRecipe => {
  const raw: IRawRecipe = {
    name: childText(recipe, "NAME"),
    boilTimeMin: childNumber(recipe, "BOIL_TIME") ?? 0,
    boilTempC: null,
    steps: [],
    hops: [],
    fermentables: [],
    miscs: [],
  };

  const equipment = childElement(recipe, "EQUIPMENT");
  if (equipment != null) {
    raw.boilTempC = childNumber(equipment, "BOILING_POINT");
  }

  const mash = childElement(recipe, "MASH");
  if (mash != null) {
    raw.steps = childElements(mash, "MASH_STEPS", "MASH_STEP").map((s) => ({
      name: childText(s, "NAME"),
      type: childText(s, "TYPE") ?? "",
      tempC: childNumber(s, "STEP_TEMP"),
      holdMin: childNumber(s, "STEP_TIME") ?? 0,
      // manche Exporte (z. B. Brewfather) lassen RAMP_TIME weg
      rampMin: childNumber(s, "RAMP_TIME") ?? 0,
      // Anzeigefeld mit Einheit, z. B. "72.0 C"
      infuseTempC: parseTempWithUnitC(childText(s, "INFUSE_TEMP")),
    }));
  }

  raw.hops = childElements(recipe, "HOPS", "HOP").map((h) => ({
    name: childText(h, "NAME"),
    amount: kgToGrams(childNumber(h, "AMOUNT")),
    use: childText(h, "USE") ?? "",
    timeMin: childNumber(h, "TIME") ?? 0,
    // nicht standardisiert; einige Programme schreiben die Whirlpooltemperatur mit
    tempC: parseTempWithUnitC(childText(h, "HOPSTAND_TEMP") ?? childText(h, "WHIRLPOOL_TEMP") ?? childText(h, "TEMPERATURE")),
  }));

  raw.fermentables = childElements(recipe, "FERMENTABLES", "FERMENTABLE").map((f) => {
    const recommend = childText(f, "RECOMMEND_MASH");
    return {
      name: childText(f, "NAME"),
      amount: kgToGrams(childNumber(f, "AMOUNT")),
      type: childText(f, "TYPE") ?? "",
      addAfterBoil: toBool(childText(f, "ADD_AFTER_BOIL")),
      recommendMash: recommend == null ? null : toBool(recommend),
      use: null,
      timeMin: null,
    };
  });

  raw.miscs = childElements(recipe, "MISCS", "MISC").map((m) => {
    const amount = childNumber(m, "AMOUNT") ?? 0;
    const isWeight = toBool(childText(m, "AMOUNT_IS_WEIGHT"));
    return {
      name: childText(m, "NAME"),
      type: childText(m, "TYPE"),
      amount: isWeight ? kgToGrams(amount) : { value: Math.max(0, amount * 1000), unit: "ml" },
      use: childText(m, "USE") ?? "",
      timeMin: childNumber(m, "TIME") ?? 0,
    };
  });

  return raw;
};

// ------------------------------------------------------------------ Brewfather-JSON lesen

type Obj = Record<string, unknown>;
const isObj = (v: unknown): v is Obj => typeof v === "object" && v != null && !Array.isArray(v);
const arr = (v: unknown): Array<Obj> => (Array.isArray(v) ? v.filter(isObj) : []);

const looksLikeRecipe = (o: Obj) => "mash" in o || "hops" in o || "fermentables" in o || "boilTime" in o;

// Rezepte aus einem Brewfather-Export: einzelnes Rezept, Sud (mit "recipe") oder Liste davon
export const listBrewfatherRecipes = (data: unknown): Array<Obj> => {
  const items = Array.isArray(data) ? data : [data];
  const result: Array<Obj> = [];
  items.forEach((item) => {
    if (!isObj(item)) {
      return;
    }
    if (isObj(item.recipe) && looksLikeRecipe(item.recipe)) {
      result.push(item.recipe);
    } else if (looksLikeRecipe(item)) {
      result.push(item);
    }
  });
  return result;
};

export const brewfatherRecipeName = (o: Obj): string | null => toText(o.name);

export const readBrewfatherRecipe = (o: Obj): IRawRecipe => {
  const equipment = isObj(o.equipment) ? o.equipment : {};
  const data = isObj(o.data) ? o.data : {};
  const mash = isObj(o.mash) ? o.mash : {};

  const steps: Array<IRawStep> = arr(mash.steps).map((s, i) => ({
    name: toText(s.name),
    type: toText(s.type) ?? "",
    tempC: toNumber(s.stepTemp),
    holdMin: toNumber(s.stepTime) ?? 0,
    rampMin: toNumber(s.rampTime) ?? 0,
    // Einmaischtemperatur je Schritt oder aus den Wasserberechnungen (data.strikeTemp) für den ersten
    infuseTempC: parseTempWithUnitC(s.infuseTemp ?? s.infuseTemperature ?? (i === 0 ? data.strikeTemp : undefined)),
  }));

  // Brewfather speichert intern metrisch: Hopfen in g, Malz in kg, Sonstiges mit eigener Einheit
  const hops: Array<IRawHop> = arr(o.hops).map((h) => ({
    name: toText(h.name),
    amount: { value: Math.max(0, toNumber(h.amount) ?? 0), unit: "g" },
    use: toText(h.use) ?? "",
    timeMin: toNumber(h.time) ?? 0,
    tempC: parseTempWithUnitC(h.temp ?? h.temperature),
  }));

  const fermentables: Array<IRawFermentable> = arr(o.fermentables).map((f) => ({
    name: toText(f.name),
    amount: kgToGrams(toNumber(f.amount)),
    type: toText(f.type) ?? "",
    addAfterBoil: toBool(f.addAfterBoil),
    recommendMash: null,
    use: toText(f.use),
    timeMin: toNumber(f.time),
  }));

  const miscs: Array<IRawMisc> = arr(o.miscs).map((m) => ({
    name: toText(m.name),
    type: toText(m.type),
    amount: { value: Math.max(0, toNumber(m.amount) ?? 0), unit: toText(m.unit) ?? "" },
    use: toText(m.use) ?? "",
    timeMin: toNumber(m.time) ?? 0,
  }));

  return {
    name: toText(o.name),
    boilTimeMin: toNumber(o.boilTime) ?? toNumber(equipment.boilTime) ?? 0,
    boilTempC: toNumber(equipment.boilTemp),
    steps,
    hops,
    fermentables,
    miscs,
  };
};

// ------------------------------------------------------------------ Umwandlung in Pläne

export interface IConvertOptions {
  t: TFn;
  fahrenheit: boolean;
}

type Target = "mash" | "boil" | "after" | null;

const AFTER_BOIL_USES = ["primary", "secondary", "fermentation", "bottling", "keg", "kegging", "packaging", "dryhop", "dry"];

export const convertRecipe = (raw: IRawRecipe, opt: IConvertOptions): IImportedBeer => {
  const { t, fahrenheit } = opt;
  const unit = fahrenheit ? "°F" : "°C";
  const maxTemp = maxTargetFor(fahrenheit);
  const toDevice = (c: number): number => (fahrenheit ? round1(c * 1.8 + 32) : round1(c));

  const beer = new ImportedBeer();
  beer.name = raw.name?.trim() || t("import.unnamed");

  const skip = (item: string, reason: string) => beer.notes.push({ kind: "skipped", item, reason });
  const adjust = (item: string, reason: string) => beer.notes.push({ kind: "adjusted", item, reason });
  const amountText = (a: IRawAmount, name: string | null) => t("import.amount_of", { amount: formatAmount(a.value), unit: a.unit, name: name ?? "" });
  const notification = (name: string, message: string, ref: NotificationRef, stepIndex: number, minutes: number): INotification => ({
    ...defaultNotification,
    name,
    message,
    timeFromStart: clampMinutes(minutes),
    buzzer: true,
    ref,
    stepIndex: ref === "start" ? 0 : stepIndex,
    done: false,
  });

  // ---- Maischrasten
  let firstRaw: IRawStep | null = null;
  raw.steps.forEach((s, i) => {
    const name = s.name?.trim() || t("import.step_name", { nr: i + 1 });
    const label = t("import.item_step", { name });
    const type = keyOf(s.type);
    if (type === "decoction") {
      skip(label, t("import.reason_decoction"));
      return;
    }
    if (type !== "temperature" && type !== "infusion") {
      skip(label, t("import.reason_step_type", { type: s.type || "–" }));
      return;
    }
    if (s.tempC == null) {
      throw new ImportError(t("import.invalid_step", { name }));
    }
    const temperature = toDevice(s.tempC);
    if (!(temperature > 0) || temperature > maxTemp) {
      skip(label, t("import.reason_step_temp", { temp: temperature, unit, max: maxTemp }));
      return;
    }
    const hold = clampMinutes(s.holdMin);
    const ramp = clampMinutes(s.rampMin);
    if (hold !== Math.round(s.holdMin) || ramp !== Math.round(s.rampMin)) {
      adjust(label, t("import.reason_time_clamped", { max: IMPORT_MAX_MINUTES }));
    }
    const step: IMashStep = {
      ...defaultMashStep,
      index: beer.mashSteps.length,
      name,
      temperature,
      stepTime: ramp,
      time: hold,
      extendStepTimeIfNeeded: true,
      // wie bisher: nur die erste Rast (Wasser aufheizen) mit Boost
      allowBoost: beer.mashSteps.length === 0,
    };
    if (beer.mashSteps.length === 0) {
      firstRaw = s;
    }
    beer.mashSteps.push(step);

    // Läutern als eigener Schritt (BeerXML kennt keinen Typ dafür, nur den Namen)
    if (/sparge|läutern|lauter/i.test(name)) {
      beer.mashNotifications.push(notification(t("import.sparge"), t("import.start_sparge"), "stepStart", step.index, 0));
    }
  });

  const firstMash = beer.mashSteps.length > 0 ? beer.mashSteps[0] : null;
  const lastMash = beer.mashSteps.length > 0 ? beer.mashSteps[beer.mashSteps.length - 1] : null;
  if (firstMash != null) {
    // Malz erst zugeben, wenn das Wasser warm ist: dort halten und auf Bestätigung warten
    firstMash.waitForConfirm = true;
    const fr = firstRaw as IRawStep | null;
    if (fr != null && keyOf(fr.type) === "infusion" && fr.infuseTempC != null) {
      const strike = toDevice(fr.infuseTempC);
      if (strike > firstMash.temperature && strike <= maxTemp) {
        firstMash.strikeTemp = strike;
      } else {
        adjust(t("import.item_strike", { temp: strike, unit }), t("import.reason_strike_implausible", { rest: firstMash.temperature, max: maxTemp, unit }));
      }
    }
  }
  if (lastMash != null) {
    // nach der letzten Rast Temperatur halten, bis das Läutern bestätigt wird
    lastMash.confirmAtEnd = true;
  } else if (raw.steps.length === 0) {
    skip(t("import.item_mash"), t("import.reason_no_mash"));
  }

  // ---- Kochrast
  const boilMinutes = clampMinutes(raw.boilTimeMin);
  if (boilMinutes > 0) {
    if (Math.round(raw.boilTimeMin) > IMPORT_MAX_MINUTES) {
      adjust(t("import.item_boil"), t("import.reason_time_clamped", { max: IMPORT_MAX_MINUTES }));
    }
    // Siedepunkt aus EQUIPMENT nur, wenn plausibel (Höhenlage: etwa 90–102 °C)
    const bp = raw.boilTempC != null && raw.boilTempC >= 85 && raw.boilTempC <= 102 ? raw.boilTempC : 100;
    beer.boilSteps.push({
      ...defaultMashStep,
      index: 0,
      name: t("import.boil"),
      temperature: toDevice(bp),
      stepTime: 0,
      time: boilMinutes,
      extendStepTimeIfNeeded: true,
      // kein Boost beim Kochen
      allowBoost: false,
    });
  } else {
    skip(t("import.item_boil"), t("import.reason_no_boil_time"));
  }
  const boilStep = beer.boilSteps.length > 0 ? beer.boilSteps[0] : null;

  // Zugabe x min vor Kochende (auf die Kochzeit begrenzt)
  const addBeforeBoilEnd = (name: string, message: string, minutesBefore: number, label: string) => {
    if (boilStep == null) {
      skip(label, t("import.reason_no_boil"));
      return;
    }
    let m = Math.max(0, Math.round(minutesBefore));
    if (m > boilStep.time) {
      adjust(label, t("import.reason_clamped_to_boil", { min: m, boil: boilStep.time }));
      m = boilStep.time;
    }
    beer.boilNotifications.push(notification(name, message, "stepEnd", boilStep.index, m));
  };
  const addAtMashStart = (name: string, message: string, label: string) => {
    if (firstMash == null) {
      skip(label, t("import.reason_no_mash"));
      return;
    }
    beer.mashNotifications.push(notification(name, message, "start", 0, 0));
  };

  // ---- Schüttung / Zucker / Extrakt
  const grains: Array<string> = [];
  raw.fermentables.forEach((f) => {
    const text = amountText(f.amount, f.name);
    const label = t("import.item_fermentable", { text });
    if (f.addAfterBoil) {
      skip(label, t("import.reason_after_boil"));
      return;
    }
    const use = keyOf(f.use);
    const type = keyOf(f.type);
    let target: Target = null;
    if (use.includes("boil")) {
      target = "boil";
    } else if (use === "mash") {
      target = "mash";
    } else if (use !== "" && AFTER_BOIL_USES.some((u) => use.includes(u))) {
      target = "after";
    } else if (type === "grain" || type === "adjunct") {
      target = "mash";
    } else if (type === "sugar" || type.includes("extract")) {
      target = "boil";
    } else if (f.recommendMash === true) {
      target = "mash";
    }

    if (target === "mash") {
      if (firstMash == null) {
        skip(label, t("import.reason_no_mash"));
      } else {
        grains.push(text);
      }
    } else if (target === "boil") {
      addBeforeBoilEnd(t("import.boil_addition"), text, f.timeMin ?? DEFAULT_BOIL_SUGAR_MINUTES, label);
    } else if (target === "after") {
      skip(label, t("import.reason_after_boil"));
    } else {
      skip(label, t("import.reason_fermentable_type", { type: f.type || "–" }));
    }
  });
  if (grains.length > 0 && firstMash != null) {
    // bisheriges Verhalten: nach der Aufheizzeit der ersten Rast (die Rast wartet zusätzlich auf Bestätigung)
    beer.mashNotifications.push(notification(t("import.add_malt"), grains.join("\n"), "start", 0, firstMash.stepTime));
  }

  // ---- Hopfen
  raw.hops.forEach((h) => {
    const text = amountText(h.amount, h.name);
    const label = t("import.item_hop", { use: h.use || "–", text });
    const use = keyOf(h.use);
    if (use === "boil") {
      // TIME = Kochdauer des Hopfens = Minuten vor Kochende
      addBeforeBoilEnd(t("import.hop"), text, h.timeMin, label);
    } else if (use === "firstwort") {
      if (lastMash != null) {
        // beim Läutern in die Pfanne: am Ende der letzten Rast
        beer.mashNotifications.push(notification(t("import.first_wort"), text, "stepEnd", lastMash.index, 0));
      } else if (boilStep != null) {
        beer.boilNotifications.push(notification(t("import.first_wort"), text, "start", 0, 0));
      } else {
        skip(label, t("import.reason_no_mash"));
      }
    } else if (use === "aroma" || use === "whirlpool" || use === "hopstand" || use === "flameout") {
      let message = text;
      const minutes = Math.max(0, Math.round(h.timeMin));
      const temp = h.tempC != null && h.tempC > 0 ? `${toDevice(h.tempC)} ${unit}` : null;
      if (minutes > 0 && temp != null) {
        message += ` – ${t("import.whirlpool_time_temp", { min: minutes, temp })}`;
      } else if (minutes > 0) {
        message += ` – ${t("import.whirlpool_time", { min: minutes })}`;
      } else if (temp != null) {
        message += ` – ${t("import.whirlpool_temp", { temp })}`;
      }
      addBeforeBoilEnd(t("import.whirlpool_hop"), message, 0, label);
    } else if (use === "dryhop" || use === "dry") {
      skip(label, t("import.reason_dry_hop"));
    } else if (use === "mash") {
      addAtMashStart(t("import.hop"), text, label);
    } else {
      skip(label, t("import.reason_unknown_use", { use: h.use || "–" }));
    }
  });

  // ---- Sonstiges (Gewürze, Klärmittel …)
  raw.miscs.forEach((m) => {
    const text = amountText(m.amount, m.name);
    const name = m.type?.trim() || t("import.misc");
    const label = t("import.item_misc", { use: m.use || "–", text });
    const use = keyOf(m.use);
    if (use === "boil") {
      addBeforeBoilEnd(name, text, m.timeMin, label);
    } else if (use === "flameout" || use === "whirlpool" || use === "aroma") {
      addBeforeBoilEnd(name, text, 0, label);
    } else if (use === "mash") {
      addAtMashStart(name, text, label);
    } else if (use === "sparge") {
      if (lastMash != null) {
        beer.mashNotifications.push(notification(name, text, "stepEnd", lastMash.index, 0));
      } else {
        skip(label, t("import.reason_no_mash"));
      }
    } else if (AFTER_BOIL_USES.some((u) => use.includes(u))) {
      skip(label, t("import.reason_after_boil"));
    } else {
      skip(label, t("import.reason_unknown_use", { use: m.use || "–" }));
    }
  });

  if (beer.mashSteps.length === 0 && beer.boilSteps.length === 0) {
    throw new ImportError(t("import.nothing_to_import"));
  }

  // gleiche Zeitpunkte (Bezug, Rast, Minute) zusammenfassen
  beer.mashNotificationsGrouped = groupNotifications(beer.mashNotifications);
  beer.boilNotificationsGrouped = groupNotifications(beer.boilNotifications);
  return beer;
};
