// Pushes a tag's current frame (its playlist + content, rendered by the shared inkboard
// renderer) to its gateway over MQTT. Tags are push-only (unlike ESP32 screens that poll
// /api/render), so content edits call this to make the change appear on the tag.
import type { Db, Device } from "../db.js";
import { getDevice } from "../db.js";
import { panelOf } from "../deviceFrame.js";
import { pickMode, getSettings } from "../data/devices.js";
import { panelGateway, knownPanel } from "./panel75.js";
import { calibration213 } from "./calibration.js";
import { sendTagImage } from "./wire.js";
import { publishImage } from "./mqtt.js";
import { setLastMode, getGateway } from "./db.js";
import { renderTagFrame, savedDesign } from "./tagRender.js";

/** inkboard mode -> gateway content type (an informational tag for the gateway). */
const CONTENT_TYPE: Record<string, string> = {
  photo: "image", todo: "todo", weather: "weather",
};

/** The tag's raw id (mac/name) from its synthetic device MAC "tag:{gw}:{raw}". */
export function tagRawMac(mac: string): string {
  return mac.split(":").slice(1).join(":");
}

/** Renders `mac` (a tag) and streams it to its gateway. Non-tag devices are ignored. */
export async function pushTagFrame(db: Db, mac: string, send = publishImage, now = new Date()): Promise<boolean> {
  const d = getDevice(db, mac);
  if (!d?.gateway_id) return false;
  const panel = panelOf(d);
  if (!panel) return false;
  const gw = getGateway(db, d.gateway_id, now.getTime());
  const tag = gw?.devices.find(t => t.mac.toUpperCase() === tagRawMac(d.mac));
  if (!gw?.online || !tag || tag.w !== panel.width || tag.h !== panel.height) return false;
  const writes: (() => void)[] = [];
  const { mode } = pickMode(db, d, now, true, write => writes.push(write));
  const design = mode === "freeform" ? savedDesign(db, d) : undefined;
  const frame = await renderTagFrame(db, d, panel, mode, now);
  const current = getDevice(db, mac);
  if (!current || current.settings !== d.settings || current.tag_sent_at !== d.tag_sent_at || current.owner_id !== d.owner_id) return false;
  if (!await sendTagImage(db, send, d.gateway_id, tag.mac, frame, CONTENT_TYPE[mode] ?? "canvas")) return false;
  // Don't overwrite edits made while the network request was in flight.
  if (getDevice(db, mac)?.settings === d.settings) for (const write of writes) write();
  setLastMode(db, mac, mode, frame, !!design && design.height > design.width, now);
  return true;
}

/** One diagnostic frame, without editing the saved canvas or advancing the playlist. */
export async function pushCalibration213(db: Db, d: Device, send = publishImage): Promise<boolean> {
  if (!d.gateway_id || d.width !== 250 || d.height !== 122) return false;
  const gw = getGateway(db, d.gateway_id);
  const tag = gw?.devices.find(t => t.mac.toUpperCase() === tagRawMac(d.mac));
  if (!gw?.online || tag?.w !== 250 || tag.h !== 122) return false;
  const { preview, wire } = calibration213();
  if (!await send(d.gateway_id, tag.mac, wire, "canvas")) return false;
  setLastMode(db, d.mac, "calibration", preview);
  return true;
}

/** BLE pushes a frame now. Wi-Fi devices check for this flag over HTTP. */
export async function requestDisplay(db: Db, d: Device): Promise<string> {
  if (!d.gateway_id) {
    db.prepare("UPDATE device SET refresh_request = refresh_request + 1 WHERE mac = ?").run(d.mac);
    if (panelGateway(db,d.mac)) return "7.5 寸主屏已加入 MQTT 下发队列";
    if (knownPanel(db,d.mac)) return "主屏离线，已排队，等待网关重新连接";
    return getSettings(db, d).live ? "已请求刷新，等待设备轮询" : "已排队，设备在线轮询或下次唤醒时更新";
  }
  try {
    return await pushTagFrame(db, d.mac) ? "已通过 MQTT 发送" : "未发送，请检查网关、价签和 MQTT 连接";
  } catch (e) {
    console.warn("[gateway] push failed", e);
    return "未发送，请检查画布尺寸及内容";
  }
}
