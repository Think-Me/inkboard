import type { Db } from "../db.js";
import { getDevice } from "../db.js";
import { getGateway, tagMac } from "./db.js";
import { getSettings, type DeviceSettings } from "../data/devices.js";
import type { publishImage } from "./mqtt.js";

/** Reporting dimensions does not establish how the gateway reads odd rows.
 * Existing "auto" settings follow the new default unless the user chose A. */
export function packing213(settings: DeviceSettings): "standard" | "legacy" {
  return settings.tagPacking === "standard" ? "standard" : "legacy";
}

/** Old Ai-M61 render.c used the flat byte index but x % 4 for its bit
 * offset. In a 250-wide canvas each odd row starts half-way into a byte.
 * Its first two pixels alias the end of the previous row on that firmware;
 * keep the shared byte intact (both edges of our templates are white). */
export function legacy213(frame: Uint8Array): Uint8Array {
  if (frame.length !== 7625) return frame;
  const out = new Uint8Array(frame);
  for (let pair = 0; pair < out.length; pair += 125) {
    for (let i = pair + 63; i < pair + 125; i++) {
      out[i] = (frame[i] << 4) | (frame[i] >>> 4);
    }
  }
  return out;
}

/** Only adjust the final wire image. Previews and stored frames stay canonical. */
export function sendTagImage(db: Db, send: typeof publishImage, gateway: string, target: string, frame: Uint8Array, kind: string) {
  if (frame.length === 7625) {
    const tags = getGateway(db, gateway)?.devices ?? [];
    const tag = target ? tags.find(t => t.mac === target || t.name === target) : tags.length === 1 ? tags[0] : undefined;
    const d = tag && getDevice(db, tagMac(gateway, tag.mac));
    if (d && tag?.w === 250 && tag.h === 122) {
      if (packing213(getSettings(db, d)) === "legacy") frame = legacy213(frame);
    }
  }
  return send(gateway, target, frame, kind);
}
