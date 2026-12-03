import type { INotification } from "@/interfaces/INotification";

export function groupBy<K, V>(list: Array<V>, keyGetter: (input: V) => K): Map<K, Array<V>> {
  const map = new Map();
  list.forEach((item) => {
    const key = keyGetter(item);
    const collection = map.get(key);
    if (!collection) {
      map.set(key, [item]);
    } else {
      collection.push(item);
    }
  });
  return map;
}

// gleicher Zeitpunkt = gleicher Bezug, gleiche Rast (nur bei stepStart/stepEnd) und gleiche Minute
export const notificationTimeKey = (n: INotification): string => `${n.ref}|${n.ref === "start" ? 0 : n.stepIndex}|${n.timeFromStart}`;

// Hinweise zum selben Zeitpunkt zu einem zusammenfassen (Namen ohne Doppelungen, Nachrichten zeilenweise)
export const groupNotifications = (notifications: Array<INotification>): Array<INotification> => {
  const result: Array<INotification> = [];
  groupBy(notifications, notificationTimeKey).forEach((group) => {
    if (group.length === 1) {
      result.push({ ...group[0] });
      return;
    }
    const names: Array<string> = [];
    const messages: Array<string> = [];
    group.forEach((n) => {
      if (!names.includes(n.name)) {
        names.push(n.name);
      }
      if (n.message.trim() !== "") {
        messages.push(n.message.trim());
      }
    });
    const first = group[0];
    result.push({
      name: names.join(" / "),
      message: messages.join("\n"),
      timeFromStart: first.timeFromStart,
      buzzer: group.some((n) => n.buzzer),
      ref: first.ref,
      stepIndex: first.ref === "start" ? 0 : first.stepIndex,
      done: false,
    });
  });
  return result;
};
