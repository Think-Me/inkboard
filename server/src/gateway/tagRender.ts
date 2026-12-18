// Small-screen rendering for BLE tags (250×122 / 400×300). inkboard's SCREENS layouts are
// designed for large panels and overflow badly on a 2.13" tag, so tags render each mode
// with the gateway's canvas engine (12 px pixel fonts) and compact layouts instead.
import type { Db } from "../db.js";
import type { Device } from "../db.js";
import type { Panel } from "../panels.js";
import { getSetting } from "../db.js";
import { asDevice } from "../data/content.js";
import { getSettings } from "../data/devices.js";
import { getModeConfig } from "../data/modeConfig.js";
import { prepareScreen, renderScreen } from "../frames.js";
import { pack2bpp } from "../render/pack.js";
import { messagesFor } from "../data/messages.js";
import { currentPhotoId, loadPhoto } from "../data/photos.js";
import { SCREENS } from "../frames.js";
import { parseTodo } from "../screens/todo.js";
import { renderCanvas, renderTodo } from "./canvas.js";
import { type Canvas as CanvasDef } from "./types.js";
import { prepareCanvas } from "./templateData.js";
import { PRESET_TEMPLATES } from "./presets.js";
import { resizeNearest, dither2bpp } from "./image.js";

const note = (text: string, w: number, h: number): CanvasDef => ({
  background: 1, width: w, height: h,
  items: [{ type: "text", text, x: 8, y: Math.round(h / 2) - 6, size: 12, color: 0, font: "fusion" }],
});

export function savedDesign(db: Db, d: Device): CanvasDef | undefined {
  const raw = asDevice(d.mac, () => getSetting(db, "mode:freeform", ""));
  try { return raw ? JSON.parse(raw) : undefined; } catch { return undefined; }
}

/** Shared by the layout picker and the renderer. An absent route draws the unsupported notice. */
export function tagLayout(panel: Panel, mode: string) {
  if (mode === "freeform") return "freeform";
  if (panel.width >= 400) return "full";
  switch (mode) {
    case "todo": case "messages": case "photo": return mode;
    case "calendar": case "datecard": case "clock": case "weather": {
      const kind = mode === "weather" ? "weather-paper" : mode === "datecard" ? "weather-date-card" : mode + "-native";
      return PRESET_TEMPLATES.find(p => p.id === kind + "-2.13");
    }
  }
}

/** A 2bpp frame drawn for the physical tag. */
export async function renderTagFrame(db: Db, d: Device, panel: Panel, mode: string, now = new Date()): Promise<Uint8Array> {
  const w = panel.width, h = panel.height;
  const layout = tagLayout(panel, mode);
  if (layout === "freeform") {
    return asDevice(d.mac, async () => {
      const def = savedDesign(db, d);
      if (!def?.items?.length) return renderCanvas(note("还没设计画布", w, h), panel);
      if (Math.max(def.width, def.height) !== w || Math.min(def.width, def.height) !== h)
        throw new Error("自由排版画布与价签尺寸不匹配");
      return renderCanvas(await prepareCanvas(db, def, d, now), panel);
    });
  }
  // 4.2" (400×300) is as capable as an inkboard screen: use the full layout (icons,
  // Chinese labels, forecast, humidity curve) via the same pipeline as canvasFor().
  if (layout === "full") {
    return asDevice(d.mac, async () => {
      const settings = getSettings(db, d);
      const extra = await prepareScreen(db, mode, now);
      const canvas = renderScreen(panel, { ...extra, now, font: settings.font, batteryV: d.battery_v ?? undefined }, mode);
      return pack2bpp(canvas, panel);
    });
  }
  // 2.13" (250×122): compact gateway canvas rendering (full layouts overflow on it).
  if (typeof layout === "object") {
    return asDevice(d.mac, async () => renderCanvas(await prepareCanvas(db, layout.canvas, d, now), panel));
  }
  switch (layout) {
    case "todo": {
      const cfg = asDevice(d.mac, () => getModeConfig(db, "todo", SCREENS.todo.config!));
      const rows = parseTodo(cfg.list).flatMap((g) => g.items.map((it) => ({ text: it.text, done: it.done })));
      return rows.length ? renderTodo(rows, w, h) : renderCanvas(note("没有待办", w, h), panel);
    }
    case "messages": {
      const m = asDevice(d.mac, () => messagesFor(db, d.mac))[0];
      if (!m) return renderCanvas(note("还没有留言", w, h), panel);
      return renderCanvas({ background: 1, width: w, height: h, items: [
        { type: "text", text: m.text.slice(0, 60), x: 8, y: 8, size: 16, color: 0, font: "fusion" },
        { type: "text", text: `—— ${m.from || "家人"}`, x: 8, y: h - 20, size: 12, color: 0, font: "fusion" },
      ] }, panel);
    }
    case "photo": {
      const p = asDevice(d.mac, () => {
        const id = currentPhotoId(db, now);
        return id ? loadPhoto(db, id) : undefined;
      });
      return p ? dither2bpp(resizeNearest(p.image, w, h)) : renderCanvas(note("相册为空", w, h), panel);
    }
    default:
      // never squeeze a large inkboard layout onto a tag: say what's not supported
      return renderCanvas(note(`「${SCREENS[mode]?.name ?? mode}」暂不支持`, w, h), panel);
  }
}
