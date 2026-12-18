// The integrated C3 panel keeps its original Wi-Fi device, owner and playlist.
// A signed presence leases MQTT delivery for this boot only. Never trust a
// bare MAC reported by a broker client, or send the device token over MQTT.
import { createCipheriv, createHmac, randomBytes, timingSafeEqual } from "node:crypto";
import { getDevice, type Db, type Device } from "../db.js";
import { getSettings } from "../data/devices.js";
import { deviceOwner } from "../data/users.js";
import { frameFor } from "../deviceFrame.js";
import { PANELS, ORIENTATIONS } from "../panels.js";
import { setLastMode } from "./db.js";

const sign = (key: Buffer | string, text: string) => createHmac("sha256", key).update(text).digest();
const alias = (key: string) => sign(key, "inkboard/75/id").toString("hex").slice(0, 24);
interface Link {
  gw: string; mac: string; boot: string; key: Buffer; seq: number; seen: number;
  request: number; delivered: number; busy: boolean; retry: number; lastSeq: number;
  owner: number | null; telemetry?: number; checked?: string; etag?: string;
}
const links = new WeakMap<Db, Map<string, Link>>();
function sessions(db: Db) {
  if (!links.has(db)) links.set(db, new Map());
  return links.get(db)!;
}
export function panelGateway(db: Db, mac: string, now = Date.now()) {
  const link = sessions(db).get(mac);
  return link && now - link.seen < 75000 ? link.gw : undefined;
}
// Keep an offline MQTT panel distinguishable from a sleeping Wi-Fi screen.
export function knownPanel(db: Db, mac: string) { return sessions(db).get(mac)?.gw; }

// A scheduled check with identical pixels advances the interval but must not
// pretend that the device received a new frame or write flash on every check.
export function panelTiming(db: Db, d: Device) {
  return { settings: d.settings || "{}", tag_sent_at: sessions(db).get(d.mac)?.checked ?? d.tag_sent_at };
}
export function detachPanel(db: Db, mac: string) { sessions(db).delete(mac); }

export function panelPresence(db: Db, gw: string, value: unknown, now = Date.now()) {
  if (typeof value !== "string" || value.length > 180 || !/^[\w.-]{1,48}$/.test(gw)) return false;
  const m = /^([a-f0-9]{24})\.([a-f0-9]{24})\.(\d{1,10})\.(\d{1,10})\.(\d{1,5})\.(-?\d{1,3})\.([a-f0-9]{64})$/.exec(value);
  if (!m) return false;
  const [, id, boot, seq, request, mv, rssi, proof] = m;
  const table = sessions(db);
  const devices = db.prepare("SELECT mac,key FROM device WHERE gateway_id IS NULL AND status='active' AND (panel IS NULL OR panel='bwr75')").all() as Pick<Device,"mac"|"key">[];
  const match = devices.find(d => alias(d.key) === id);
  if (!match) return false;
  const key = sign(match.key, "inkboard/75/v1|" + gw + "|" + boot);
  if (!timingSafeEqual(sign(key, value.slice(0, -65)), Buffer.from(proof, "hex"))) return false;
  const d = getDevice(db, match.mac)!;
  const old = table.get(d.mac);
  const same = old && old.boot === boot && old.gw === gw;
  if (same && Number(seq) <= old.seq) return false;
  const link: Link = same ? old : {
    gw, mac: d.mac, boot, key, delivered: 0, retry: 0, lastSeq: 0, owner: d.owner_id,
    checked: Number(request) ? undefined : new Date(now).toISOString(),
    seen: 0, seq: 0, request: 0, busy: false,
  };
  link.seen = now;
  link.seq = Number(seq);
  link.request = Number(request);
  table.set(d.mac, link);
  if (!link.telemetry || now - link.telemetry >= 600000) {
    link.telemetry = now;
    db.prepare("INSERT INTO telemetry (mac, ts, battery_v, rssi) VALUES (?, ?, ?, ?)")
      .run(d.mac, new Date(now).toISOString(), Number(mv) / 1000 || null, Number(rssi));
  }
  db.prepare(`UPDATE device SET panel='bwr75', width=800, height=480, colors=3, inch='7.5',
    last_seen=?, rssi=?, battery_v=? WHERE mac=?`).run(new Date(now).toISOString(), Number(rssi), Number(mv) / 1000 || null, d.mac);
  return true;
}

// A fresh random frame ID and a big-endian packet number form the GCM IV.
// Packet 0 carries the signed-presence counter and display rotation.
// Each of packets 1..200 must authenticate before it is appended to flash.
export function* panelPackets(key: Buffer, seq: number, rotation: number, body: Uint8Array) {
  if (body.length !== 96000) throw new Error("unexpected 7.5 inch frame length");
  const iv = randomBytes(16);
  const id = iv.subarray(0,12).toString("hex");
  const header = Buffer.alloc(5);
  header.writeUInt32BE(seq);
  header[4] = rotation;
  for (let i = 0; i <= 200; ++i) {
    iv.writeUInt32BE(i,12);
    const plain = i ? body.subarray((i-1)*480, i*480) : header;
    const cipher = createCipheriv("aes-256-gcm", key, iv);
    const data = Buffer.concat([cipher.update(plain), cipher.final(), cipher.getAuthTag()]).toString("base64");
    const proof = sign(key, "ack|" + id + "|" + i).toString("hex");
    yield { command: { cmd: "lcd", id, i, data }, proof };
  }
}
export type PanelSend = (gw: string, packets: ReturnType<typeof panelPackets>, valid: () => boolean) => Promise<boolean>;

export async function tickPanels(db: Db, send: PanelSend, due: (d: Device, now: Date) => Date | undefined, now = new Date()) {
  await Promise.all([...sessions(db).values()].map(async link => {
    const { mac, gw, request } = link;
    if (link.busy || link.retry > +now || link.lastSeq >= link.seq || !panelGateway(db,mac,+now)) return;
    const snapshot = getDevice(db,mac);
    const d = snapshot && snapshot.owner_id == null && deviceOwner(db,mac) !== undefined
      ? getDevice(db,mac) : snapshot;
    if (!d || d.status !== "active" || d.gateway_id || d.panel !== "bwr75") return detachPanel(db, mac);
    const manual = request !== link.delivered || d.refresh_request > 0 || link.owner !== d.owner_id;
    // A button wake configured as web-only leaves the screen unchanged.
    const scheduleDevice = { ...d, ...panelTiming(db, d) };
    if (!manual && (d.owner_id == null || (due(scheduleDevice,now)?.getTime() ?? Infinity) > +now)) return;
    link.busy = true;
    link.retry = +now + 15000;
    const valid = () => {
      const current = db.isOpen && getDevice(db,mac);
      return !!current && current.key === d.key && current.owner_id === d.owner_id && current.status === "active"
        && current.settings === d.settings && sessions(db).get(mac) === link;
    };
    try {
      const writes: (()=>void)[] = [];
      const { frame, mode } = await frameFor(db, d, PANELS.bwr75, now, {
        advance: true, prefer2bpp: true, commit: write => writes.push(write),
        ctx: { mac, batteryV: d.battery_v ?? undefined, rssi: d.rssi ?? undefined, requestNo: d.requests + 1 },
      });
      if (!valid()) return;
      const { orientation } = getSettings(db,d);
      const rotation = ORIENTATIONS.findIndex(([o]) => o === orientation);
      if (manual || link.etag !== frame.etag) {
        link.lastSeq = link.seq;
        const packets = panelPackets(link.key, link.lastSeq, rotation, frame.body);
        if (!await send(gw, packets, valid) || !valid()) return;
        setLastMode(db,mac,mode,frame.body,false,now);
        link.etag = frame.etag;
      }
      for (const write of writes) write();
      link.checked = now.toISOString();
      db.prepare(`UPDATE device SET requests=requests+1,
        refresh_request=CASE WHEN refresh_request=? THEN 0 ELSE refresh_request END WHERE mac=?`).run(d.refresh_request,mac);
      link.delivered = request;
      link.owner = d.owner_id;
      link.retry = 0;
    } catch (e) {
      console.warn("[panel75] delivery failed", mac, e);
    } finally {
      link.busy = false;
    }
  }));
}
