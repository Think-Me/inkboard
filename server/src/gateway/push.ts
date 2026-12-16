// Pushes a tag's current frame (its playlist + content, rendered by the shared inkboard
// renderer) to its gateway over MQTT. Tags are push-only (unlike ESP32 screens that poll
// /api/render), so content edits call this to make the change appear on the tag.
import type { Db } from "../db.js";
import { getDevice } from "../db.js";
import { panelOf } from "../deviceFrame.js";
import { pickMode } from "../data/devices.js";
import { publishImage } from "./mqtt.js";
import { setLastMode } from "./db.js";
import { renderTagFrame } from "./tagRender.js";

/** inkboard mode -> gateway content type (an informational tag for the gateway). */
const CONTENT_TYPE: Record<string, string> = {
  photo: "image", todo: "todo", weather: "weather",
};

/** The tag's raw id (mac/name) from its synthetic device MAC "tag:{gw}:{raw}". */
export function tagRawMac(mac: string): string {
  return mac.split(":").slice(2).join(":");
}

/** Renders `mac` (a tag) and streams it to its gateway. Non-tag devices are ignored. */
export async function pushTagFrame(db: Db, mac: string): Promise<boolean> {
  const d = getDevice(db, mac);
  if (!d?.gateway_id) return false;
  const panel = panelOf(d);
  if (!panel) return false;
  const { mode } = pickMode(db, d, new Date(), false);
  // small-screen rendering: inkboard's layouts overflow on a 2.13" tag
  const frame = await renderTagFrame(db, d, panel, mode);
  setLastMode(db, mac, mode); // remember what the tag shows, for the overview echo
  return publishImage(d.gateway_id, tagRawMac(mac), frame, CONTENT_TYPE[mode] ?? "canvas");
}
