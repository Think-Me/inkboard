// BLE tags never poll HTTP. Heartbeats describe availability only, not delivery.
import type { Db, Device } from "../db.js";
import { getSettings } from "../data/devices.js";
import type { Schedule } from "../schedule.js";
import { runAs } from "../scope.js";
import { tickPanels } from "./panel75.js";
import { gatewayOnline, publishImage, publishPanel } from "./mqtt.js";
import { pushTagFrame } from "./push.js";

/** Use local time for day/night windows, elapsed minutes for the interval.
 * A disabled window is skipped even if the previous window had a missed push. */
export function nextTagSend(d: Pick<Device, "tag_sent_at" | "settings">, s: Schedule, now: Date): Date | undefined {
  if (!d.settings || (!s.dayMinutes && !s.nightMinutes)) return;
  const start = new Date(now);
  start.setHours(s.dayStartHour, 0, 0, 0);
  const end = new Date(now);
  end.setHours(s.dayEndHour, 0, 0, 0);
  const day = now >= start && now < end;
  const allDay = s.dayStartHour === 0 && s.dayEndHour === 24;
  const step = day ? s.dayMinutes : s.nightMinutes;
  const nextDay = new Date(start);
  if (now >= start) nextDay.setDate(start.getDate() + 1);
  if (!step) return allDay ? undefined : day ? end : nextDay;
  if (!d.tag_sent_at) return now;
  const last = new Date(d.tag_sent_at);
  const due = new Date(last.getTime() + step * 60_000);
  if (due <= now) return now;
  if (allDay || s.dayMinutes === s.nightMinutes) return due;
  if (!day) {
    if (due < nextDay) return due;
    if (s.dayMinutes) return nextDay;
    const nextNight = new Date(nextDay);
    nextNight.setHours(s.dayEndHour, 0, 0, 0);
    return nextNight;
  }
  if (last < start) return now;
  if (due < end) return due;
  if (!s.nightMinutes) return nextDay;
  const night = new Date(Math.max(end.getTime(), last.getTime() + s.nightMinutes * 60_000));
  return night < nextDay ? night : nextDay;
}

export function tagScheduler(db: Db, send = publishImage) {
  const busy = new Set<string>();
  return async (now = new Date()) => {
    const rows = db.prepare(`
      SELECT mac, owner_id, settings, tag_sent_at FROM device
      WHERE gateway_id IS NOT NULL AND status = 'active' AND owner_id IS NOT NULL AND settings IS NOT NULL
    `).all() as Pick<Device, "mac" | "owner_id" | "settings" | "tag_sent_at">[];
    await Promise.all(rows.map(async device => {
      const { mac, owner_id } = device;
      if (busy.has(mac) || owner_id == null) return;
      busy.add(mac);
      try {
        await runAs(owner_id, async () => {
          const next = nextTagSend(device, getSettings(db, device).schedule, now);
          if (next && next <= now) await pushTagFrame(db, mac, send, now);
        }, mac);
      } catch (err) {
        console.warn("[gateway] scheduled push failed", mac, err);
      } finally {
        busy.delete(mac);
      }
    }));
  };
}

export function startTagScheduler(db: Db): void {
  if (!process.env.MQTT_BROKER) return;
  const tick = tagScheduler(db);
  let count = 0;
  const timer = setInterval(() => {
    if (db.isOpen === false) return clearInterval(timer);
    if (!gatewayOnline()) return;
    void tickPanels(db, publishPanel, (d, now) => nextTagSend(d, getSettings(db,d).schedule, now)).catch(err => console.warn("[panel75] schedule", err));
    if (++count % 10 === 0) void tick().catch(err => console.warn("[gateway] schedule", err));
  }, 1000);
  timer.unref();
}
