// MQTT link to the Ai-M61 gateways, ported from the Go server: subscribe gw/+/status and
// gw/+/resp, publish commands to gw/{id}/cmd, and stream images in img_b/img_c/img_e chunks.
// Enabled only when MQTT_BROKER is set (the inkboard-only install needs no broker).
import mqtt from "mqtt";
import { panelPresence, type PanelSend } from "./panel75.js";
import type { Db } from "../db.js";
import { upsertGateway, upsertTagDevice, tagWithSize, setHeartbeatSec } from "./db.js";
import { type TagDevice } from "./types.js";

let client: mqtt.MqttClient | undefined;

export function startGatewayMqtt(db: Db): void {
  const broker = process.env.MQTT_BROKER;
  if (!broker) return;
  const clientId = process.env.MQTT_CLIENT_ID ?? "inkboard-gateway";
  client = mqtt.connect(broker, {
    username: process.env.MQTT_USERNAME || undefined,
    password: process.env.MQTT_PASSWORD || undefined,
    clientId,
    reconnectPeriod: 3000,
    connectTimeout: 10_000,
  });

  client.on("connect", () => {
    client!.subscribe(["gw/+/status", "gw/+/resp"]);
    console.log(`[gateway] MQTT connected ${broker}`);
  });

  client.on("message", (topic, payload, packet) => {
    const parts = topic.split("/");
    if (parts.length !== 3) return;
    const gwId = parts[1], kind = parts[2];
    if (kind === "status") {
      try {
        const s = JSON.parse(payload.toString()) as { gw?: string; content?: string; devices?: TagDevice[]; hb?: number; p75?: string };
        if (!packet.retain && s.p75) panelPresence(db, gwId, s.p75);
        const tags = (s.devices ?? []).map(tag => tagWithSize(db, gwId, tag));
        upsertGateway(db, gwId, s.content ?? "", tags);
        if (typeof s.hb === "number" && s.hb >= 2 && s.hb <= 55) setHeartbeatSec(db, gwId, s.hb);
        for (const tag of tags) upsertTagDevice(db, gwId, tag);
      } catch (e) {
        console.warn(`[gateway] status parse fail ${gwId}: ${e instanceof Error ? e.message : e}`);
      }
    } else if (kind === "resp") {
      let msg: { gw?: string; cmd?: string; ok?: boolean; id?: string; i?: number; proof?: string } = {};
      try { msg = JSON.parse(payload.toString()); } catch { /* not JSON */ }
      const cmd = String(msg.cmd ?? "");
      if (packet.retain || (msg.gw && msg.gw !== gwId)) return;
      if (cmd === "lcd") {
        const ack = panelAcks.get(gwId);
        if (ack && ack.id === msg.id && ack.i === msg.i && (msg.ok === false || msg.proof === ack.proof))
          ack.finish(msg.ok === true);
        return;
      }
      const gw = gwId;
      const w = waiters.find((x) => x.gwId === gw && x.cmd === cmd);
      if (w) w.finish(msg.ok === true);
      // image chunk acks are frequent: only log non-image / failures
      if (!cmd.startsWith("img_") || msg.ok !== true) {
        console.log(`[gateway] resp ${gwId}: ${payload.toString().slice(0, 200)}`);
      }
    }
  });

  client.on("error", (e) => console.warn(`[gateway] MQTT error: ${e.message}`));
}

export function gatewayOnline(): boolean {
  return client?.connected ?? false;
}

/** Publishes a command object to a gateway's cmd topic. */
export function publishCommand(gwId: string, cmd: Record<string, unknown>): boolean {
  if (!client?.connected) return false;
  client.publish(`gw/${gwId}/cmd`, JSON.stringify(cmd), { qos: 0 });
  return true;
}

/** Builds the img_b + N×img_c + img_e commands, each carrying `dev` when set. */
export function buildImageCommands(dev: string, data: Uint8Array, contentType: string): Record<string, unknown>[] {
  const withDev = (m: Record<string, unknown>) => {
    if (dev) m["dev"] = dev;
    return m;
  };
  const out: Record<string, unknown>[] = [withDev({ cmd: "img_b", total: data.length, content: contentType })];
  const chunk = 480;
  for (let i = 0; i < data.length; i += chunk) {
    const end = Math.min(i + chunk, data.length);
    const b64 = Buffer.from(data.buffer, data.byteOffset + i, end - i).toString("base64");
    out.push(withDev({ cmd: "img_c", data: b64 }));
  }
  out.push(withDev({ cmd: "img_e" }));
  return out;
}

/** Streams a 2bpp image to a gateway (a target `dev`, empty = the gateway's default). */
export async function publishImage(gwId: string, dev: string, data: Uint8Array, contentType: string): Promise<boolean> {
  return enqueue(gwId, () => stream(gwId, dev, data, contentType));
}

// One wire queue per gateway for both BLE and the local SPI panel.
async function enqueue(gwId: string, work: () => Promise<boolean>) {
  const prev = queues.get(gwId) ?? Promise.resolve(true);
  const next = prev.catch(() => false).then(work);
  queues.set(gwId, next);
  try { return await next; }
  finally { if (queues.get(gwId) === next) queues.delete(gwId); }
}

const queues = new Map<string, Promise<boolean>>();

/** Publishes a command and waits for the gateway's resp ack. */
export async function publishCommandWithAck(gwId: string, cmd: Record<string, unknown>, timeoutMs = 3000): Promise<"ok" | "fail" | "timeout"> {
  const name = String(cmd.cmd ?? "");
  let timedOut = false;
  let timer: ReturnType<typeof setTimeout> | undefined;
  let finishFn: ((ok: boolean) => void) | undefined;
  const promise = new Promise<boolean>((resolve) => {
    let done = false;
    let waiter!: AckWaiter;
    const finish = (ok: boolean) => {
      if (done) return;
      done = true;
      clearTimeout(timer);
      const i = waiters.indexOf(waiter);
      if (i >= 0) waiters.splice(i, 1);
      resolve(ok);
    };
    timer = setTimeout(() => { timedOut = true; finish(false); }, timeoutMs);
    waiter = { gwId, cmd: name, finish };
    finishFn = finish;
    waiters.push(waiter);
  });
  if (!publishCommand(gwId, cmd)) { finishFn?.(false); return "fail"; }
  const ok = await promise;
  return ok ? "ok" : timedOut ? "timeout" : "fail";
}

interface AckWaiter { gwId: string; cmd: string; finish: (ok: boolean) => void; }
const waiters: AckWaiter[] = [];

/** Waits for the gateway's gw/{id}/resp ack for `cmd`. */
function waitForAck(gwId: string, cmd: string, timeoutMs = 6000): { promise: Promise<boolean>; cancel: () => void } {
  let waiter!: AckWaiter;
  let done = false;
  const promise = new Promise<boolean>((resolve) => {
    const finish = (ok: boolean) => {
      if (done) return;
      done = true;
      clearTimeout(timer);
      const i = waiters.indexOf(waiter);
      if (i >= 0) waiters.splice(i, 1);
      resolve(ok);
    };
    const timer = setTimeout(() => finish(false), timeoutMs);
    waiter = { gwId, cmd, finish };
    waiters.push(waiter);
  });
  return { promise, cancel: () => waiter.finish(false) };
}

/** One attempt: send each command and wait for the gateway to acknowledge it. */
async function sendImageOnce(gwId: string, dev: string, data: Uint8Array, contentType: string): Promise<boolean> {
  for (const cmd of buildImageCommands(dev, data, contentType)) {
    const name = String(cmd.cmd ?? "");
    const ack = waitForAck(gwId, name, name === "img_e" ? 8000 : 6000);
    if (!publishCommand(gwId, cmd)) { ack.cancel(); return false; }
    if (!(await ack.promise)) {
      console.warn(`[gateway] no ack for ${name} on ${gwId} (dev=${dev})`);
      return false;
    }
  }
  return true;
}

async function stream(gwId: string, dev: string, data: Uint8Array, contentType: string) {
  // Ack-paced streaming: a dropped/stalled MQTT packet aborts the attempt and the whole
  // image is resent (img_b resets the gateway's canvas), instead of silently producing a
  // short/corrupt frame.
  for (let attempt = 0; attempt < 2; attempt++) {
    if (await sendImageOnce(gwId, dev, data, contentType)) return true;
    if (attempt === 0) await new Promise((r) => setTimeout(r, 1500));
  }
  return false;
}

interface PanelAck { id: string; i: number; proof: string; finish: (ok: boolean) => void }
const panelAcks = new Map<string, PanelAck>();

export const publishPanel: PanelSend = (gw, packets, valid) => enqueue(gw, async () => {
  for (const { command, proof } of packets) {
    if (!valid()) return false;
    const ok = await new Promise<boolean>(resolve => {
      const finish = (result: boolean) => {
        clearTimeout(timer);
        panelAcks.delete(gw);
        resolve(result);
      };
      const timer = setTimeout(() => finish(false), 6000);
      panelAcks.set(gw, { id: command.id, i: command.i, proof, finish });
      if (!publishCommand(gw, command)) finish(false);
    });
    if (!ok) return false;
  }
  return true;
});
