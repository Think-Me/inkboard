// Persistence for gateways (Ai-M61 + BLE tags). The gateway reports its tag list over
// MQTT; the server stores the last-seen state and the admin-configured todo list and
// heartbeat interval. "online" is derived from last_seen (offline after 60s).
import type { Db } from "../db.js";
import { type Gateway, type TagDevice, type TodoItem } from "./types.js";

export const OFFLINE_AFTER_SEC = 60;

export function initGatewayDb(db: Db): void {
  db.exec(`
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
