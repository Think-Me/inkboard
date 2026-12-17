// MQTT link to the Ai-M61 gateways, ported from the Go server: subscribe gw/+/status and
// gw/+/resp, publish commands to gw/{id}/cmd, and stream images in img_b/img_c/img_e chunks.
// Enabled only when MQTT_BROKER is set (the inkboard-only install needs no broker).
import mqtt from "mqtt";
import type { Db } from "../db.js";
import { upsertGateway, upsertTagDevice, tagWithSize } from "./db.js";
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

  client.on("message", (topic, payload) => {
    const parts = topic.split("/");
    if (parts.length < 3) return;
    const gwId = parts[1], kind = parts[2];
    if (kind === "status") {
      try {
        const s = JSON.parse(payload.toString()) as { gw?: string; content?: string; devices?: TagDevice[] };
        const tags = (s.devices ?? []).map(tag => tagWithSize(db, gwId, tag));
        upsertGateway(db, gwId, s.content ?? "", tags);
        for (const tag of tags) upsertTagDevice(db, gwId, tag);
      } catch (e) {
        console.warn(`[gateway] status parse fail ${gwId}: ${e instanceof Error ? e.message : e}`);
      }
    } else if (kind === "resp") {
      console.log(`[gateway] resp ${gwId}: ${payload.toString().slice(0, 200)}`);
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
  // The gateway owns a single image assembly buffer. Never interleave two streams.
  const prev = queues.get(gwId) ?? Promise.resolve(true);
  const next = prev.catch(() => false).then(() => stream(gwId, dev, data, contentType));
  queues.set(gwId, next);
  try { return await next; }
  finally { if (queues.get(gwId) === next) queues.delete(gwId); }
}

const queues = new Map<string, Promise<boolean>>();
async function stream(gwId: string, dev: string, data: Uint8Array, contentType: string) {
  for (const cmd of buildImageCommands(dev, data, contentType)) {
    if (!publishCommand(gwId, cmd)) return false;
    if (cmd.cmd === "img_c") await new Promise((r) => setTimeout(r, 20)); // gap between chunks
  }
  return true;
}
