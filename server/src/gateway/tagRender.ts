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
import { tagBatteryPercent } from "./db.js";
import { renderWeather, fetchWeather } from "./weather.js";
import { resizeNearest, dither2bpp } from "./image.js";

const note = (text: string, w: number, h: number): CanvasDef => ({
  background: 1, width: w, height: h,
  items: [{ type: "text", text, x: 8, y: Math.round(h / 2) - 6, size: 12, color: 0, font: "fusion" }],
});

/** A 2bpp frame for `mode` drawn for a tag's panel. */
export async function renderTagFrame(db: Db, d: Device, panel: Panel, mode: string): Promise<Uint8Array> {
  const w = panel.width, h = panel.height;
  // 4.2" (400×300) is as capable as an inkboard screen: use the full layout (icons,
  // Chinese labels, forecast, humidity curve) via the same pipeline as canvasFor().
  if (w >= 400) {
    const now = new Date();
    return asDevice(d.mac, async () => {
      const settings = getSettings(db, d);
      const extra = await prepareScreen(db, mode, now);
      const canvas = renderScreen(panel, { ...extra, now, font: settings.font, batteryV: d.battery_v ?? undefined }, mode);
      return pack2bpp(canvas, panel);
    });
  }
  // 2.13" (250×122): compact gateway canvas rendering (full layouts overflow on it).
  switch (mode) {
    case "weather": {
      try {
        const { temp, code } = await fetchWeather(process.env.WEATHER_LAT ?? "30.6918", process.env.WEATHER_LON ?? "111.2860");
        return renderWeather(temp, code, w, h, process.env.WEATHER_CITY ?? "");
      } catch { return renderCanvas(note("天气暂不可用", w, h), panel); }
    }
    case "todo": {
      const cfg = asDevice(d.mac, () => getModeConfig(db, "todo", SCREENS.todo.config!));
      const rows = parseTodo(cfg.list).flatMap((g) => g.items.map((it) => ({ text: it.text, done: it.done })));
      return rows.length ? renderTodo(rows, w, h) : renderCanvas(note("没有待办", w, h), panel);
    }
    case "freeform": {
      const v = asDevice(d.mac, () => getSetting(db, "mode:freeform", ""));
      let def: CanvasDef | undefined;
      try { def = v ? JSON.parse(v) as CanvasDef : undefined; } catch { /* ignore */ }
      if (!def) return renderCanvas(note("还没设计画布", w, h), panel);
      // a battery widget on the canvas shows the tag's real charge (0–4 bars)
      if (d.battery_v) {
        const lvl = Math.max(0, Math.min(4, Math.round(tagBatteryPercent(Math.round(d.battery_v * 1000)) / 25)));
        for (const it of def.items) if (it.type === "device" && it.device === "battery") it.preview = String(lvl);
      }
      return renderCanvas({ ...def, width: w, height: h }, panel);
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
        const id = currentPhotoId(db, new Date());
        return id ? loadPhoto(db, id) : undefined;
      });
      return p ? dither2bpp(resizeNearest(p.image, w, h)) : renderCanvas(note("相册为空", w, h), panel);
    }
    default:
      // never squeeze a large inkboard layout onto a tag: say what's not supported
      return renderCanvas(note(`「${SCREENS[mode]?.name ?? mode}」暂不支持`, w, h), panel);
  }
}
