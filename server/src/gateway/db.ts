// Persistence for gateways (Ai-M61 + BLE tags). The gateway reports its tag list over
// MQTT; the server stores the last-seen state and the admin-configured todo list and
// heartbeat interval. "online" is derived from last_seen (offline after 60s).
import type { Db } from "../db.js";
import { getDevice, normalizeMac, rawSetting } from "../db.js";
import { randomBytes } from "node:crypto";
import { type Gateway, type TagDevice, type TodoItem } from "./types.js";
import { tagPanel } from "./panel.js";

export const OFFLINE_AFTER_SEC = 60;

export function initGatewayDb(db: Db): void {
  db.exec(`
    CREATE TABLE IF NOT EXISTS tag_frame (
      mac TEXT PRIMARY KEY REFERENCES device(mac) ON DELETE CASCADE,
      frame BLOB NOT NULL,
      portrait INTEGER NOT NULL DEFAULT 0
    );
    CREATE TABLE IF NOT EXISTS gateway (
      id            TEXT PRIMARY KEY,
      last_seen     INTEGER NOT NULL DEFAULT 0,
      content       TEXT NOT NULL DEFAULT '',
      devices       TEXT NOT NULL DEFAULT '[]',
      todo_items    TEXT NOT NULL DEFAULT '[]',
      heartbeat_sec INTEGER NOT NULL DEFAULT 0
    );
  `);
}

function row(g: { id: string; last_seen: number; content: string; devices: string; todo_items: string; heartbeat_sec: number }, now: number): Gateway {
  let devices: TagDevice[] = [], todoItems: TodoItem[] = [];
  try { devices = JSON.parse(g.devices) as TagDevice[]; } catch { /* keep [] */ }
  try { todoItems = JSON.parse(g.todo_items) as TodoItem[]; } catch { /* keep [] */ }
  return {
    id: g.id,
    online: now - g.last_seen < OFFLINE_AFTER_SEC,
    content: g.content,
    devices,
    lastSeen: g.last_seen,
    todoItems,
    heartbeatSec: g.heartbeat_sec,
  };
}

export function listGateways(db: Db, now = Date.now()): Gateway[] {
  const sec = Math.floor(now / 1000);
  return (db.prepare("SELECT * FROM gateway ORDER BY last_seen DESC").all() as {
    id: string; last_seen: number; content: string; devices: string; todo_items: string; heartbeat_sec: number;
  }[]).map((g) => row(g, sec));
}

export function getGateway(db: Db, id: string, now = Date.now()): Gateway | undefined {
  const sec = Math.floor(now / 1000);
  const g = db.prepare("SELECT * FROM gateway WHERE id = ?").get(id) as
    { id: string; last_seen: number; content: string; devices: string; todo_items: string; heartbeat_sec: number } | undefined;
  return g ? row(g, sec) : undefined;
}

/** Records a gateway status report (upsert), returning the stored row. */
export function upsertGateway(db: Db, id: string, content: string, devices: TagDevice[]): void {
  db.prepare(`
    INSERT INTO gateway (id, last_seen, content, devices) VALUES (?, ?, ?, ?)
    ON CONFLICT(id) DO UPDATE SET last_seen = excluded.last_seen, content = excluded.content, devices = excluded.devices
  `).run(id, Math.floor(Date.now() / 1000), content, JSON.stringify(devices));
}

export function setTodoItems(db: Db, id: string, items: TodoItem[]): void {
  db.prepare(`
    INSERT INTO gateway (id, todo_items) VALUES (?, ?)
    ON CONFLICT(id) DO UPDATE SET todo_items = excluded.todo_items
  `).run(id, JSON.stringify(items));
}

export function setHeartbeatSec(db: Db, id: string, sec: number): void {
  db.prepare(`
    INSERT INTO gateway (id, heartbeat_sec) VALUES (?, ?)
    ON CONFLICT(id) DO UPDATE SET heartbeat_sec = excluded.heartbeat_sec
  `).run(id, sec);
}

/** A tag's logical MAC in the device table (synthetic, never clashes with an ESP32 MAC). */
export function tagMac(gwId: string, tagMac: string): string {
  return normalizeMac(`tag:${gwId}:${tagMac}`);
}

export function tagWithSize(db: Db, gwId: string, tag: TagDevice): TagDevice {
  if (tag.w && tag.h && !tag.manualSize) return tag;
  // Some old gateways report only a BLE advertising name, even for a 4.2" tag.
  const model = rawSetting(db, "tag-size:" + tagMac(gwId, tag.mac)) ?? tag.name;
  if (/zkc42b/i.test(model)) return { ...tag, w: 400, h: 300, manualSize: true };
  if (/zkc21b/i.test(model)) return { ...tag, w: 250, h: 122, manualSize: true };
  return tag;
}

/**
 * Registers / refreshes a BLE tag as a logical device (a "screen" in the device table),
 * so the overview, todo/messages/photo editors and the render path all treat it like any
 * screen. New tags are bound to the first administrator.
 */
export function upsertTagDevice(db: Db, gwId: string, tag: TagDevice): string {
  const mac = tagMac(gwId, tag.mac);
  const panel = tagPanel(tag.w ?? 250, tag.h ?? 122);
  const nowIso = new Date().toISOString();
  const batteryV = typeof tag.battery_mv === "number" ? tag.battery_mv / 1000 : null;
  const rssi = typeof tag.rssi === "number" ? tag.rssi : null;
  const existing = getDevice(db, mac);
  if (existing) {
    db.prepare("UPDATE device SET name = ?, panel = ?, width = ?, height = ?, colors = ?, gateway_id = ?, last_seen = ?, battery_v = ?, rssi = ? WHERE mac = ?")
      .run(tag.name || null, panel.id, tag.w ?? null, tag.h ?? null, 4, gwId, nowIso, batteryV, rssi, mac);
  } else {
    db.prepare("INSERT INTO device (mac, key, panel, width, height, colors, name, status, created_at, last_seen, gateway_id, battery_v, rssi) VALUES (?, ?, ?, ?, ?, ?, ?, 'active', ?, ?, ?, ?, ?)")
      .run(mac, randomBytes(16).toString("hex"), panel.id, tag.w ?? null, tag.h ?? null, 4, tag.name || null, nowIso, nowIso, gwId, batteryV, rssi);
    const admin = db.prepare("SELECT id FROM user WHERE admin = 1 ORDER BY id LIMIT 1").get() as { id: number } | undefined;
    if (admin) db.prepare("UPDATE device SET owner_id = ? WHERE mac = ?").run(admin.id, mac);
  }
  return mac;
}

/**
 * CR2450 (3 V lithium-manganese coin cell) discharge curve: 3.0 V full, 2.3 V empty.
 * Millivolts → percent.
 */
const CR2450_CURVE: [number, number][] = [
  [2300, 0], [2400, 5], [2500, 15], [2600, 30], [2700, 50], [2800, 70], [2900, 90], [3000, 100],
];

export function tagBatteryPercent(mv: number): number {
  if (mv <= CR2450_CURVE[0][0]) return 0;
  for (let i = 1; i < CR2450_CURVE.length; i++) {
    const [v1, p1] = CR2450_CURVE[i];
    if (mv <= v1) {
      const [v0, p0] = CR2450_CURVE[i - 1];
      return Math.round(p0 + ((mv - v0) * (p1 - p0)) / (v1 - v0));
    }
  }
  return 100;
}

/** Keep the pixels sent to the gateway, including the original viewing direction. */
export function lastFrame(db: Db, mac: string) {
  return db.prepare("SELECT frame, portrait FROM tag_frame WHERE mac = ?").get(mac) as
    { frame: Uint8Array; portrait: number } | undefined;
}

export function setLastMode(db: Db, mac: string, mode: string, frame: Uint8Array, portrait = false, sentAt = new Date()): void {
  db.prepare("INSERT OR REPLACE INTO tag_frame(mac, frame, portrait) VALUES (?, ?, ?)").run(mac, frame, Number(portrait));
  db.prepare("UPDATE device SET last_mode = ?, tag_sent_at = ? WHERE mac = ?").run(mode, sentAt.toISOString(), mac);
}

/**
 * Deletes a gateway and the tags registered under it. A tag's device record carries the
 * gateway in its synthetic MAC (`tag:{gw}:{raw}`), so the same physical tag connected to
 * another (online) gateway has its own record and is left untouched.
 */
export function deleteGateway(db: Db, id: string): void {
  db.prepare("DELETE FROM tag_frame WHERE mac IN (SELECT mac FROM device WHERE gateway_id = ?)").run(id);
  db.prepare("DELETE FROM device WHERE gateway_id = ?").run(id);
  db.prepare("DELETE FROM gateway WHERE id = ?").run(id);
}
