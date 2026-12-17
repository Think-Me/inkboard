// Gateway HTTP API, ported from the Go server (main.go): the gateway list, command /
// image / todo / canvas / weather endpoints, plus the canvas designer's own endpoints
// (fonts, canvas preview/measure, weather preview) and the designer page itself.
import type { Hono } from "hono";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import type { Db } from "../db.js";
import { getDevice, setSetting } from "../db.js";
import { asDevice } from "../data/content.js";
import { getSettings, saveSettings } from "../data/devices.js";
import { listGateways, getGateway, setTodoItems, setHeartbeatSec, tagMac, setLastMode } from "./db.js";
import { publishCommand, publishImage } from "./mqtt.js";
import { renderCanvas, renderCanvasPng, measureItems, weatherDesc, renderTodo } from "./canvas.js";
import { fetchWeather, renderWeather } from "./weather.js";
import { processImage } from "./image.js";
import { targetSize } from "./screen_specs.js";
import { tagPanel } from "./panel.js";
import { PRESET_TEMPLATES } from "./presets.js";
import { type Canvas as CanvasDef, type TodoItem } from "./types.js";

const FONT_LIST = [
  { id: "wenquanyi", name: "文泉驿 9号", group: "墨水屏点阵" },
  { id: "fusion", name: "缝合像素 · 简体中文", group: "墨水屏点阵" },
];

const indexHtml = fileURLToPath(new URL("../../assets/gateway/index.html", import.meta.url));

/** Marks the mode last pushed to a tag (the overview echoes this instead of the playlist). */
function markTagMode(db: Db, gwId: string, dev: string, mode: string): void {
  const tag = getGateway(db, gwId)?.devices.find((d) => d.mac === dev || d.name === dev);
  if (tag) setLastMode(db, tagMac(gwId, tag.mac), mode);
}

export function gatewayApiRoutes(app: Hono, db: Db): void {
  // The canvas designer (merged from gateway-server), served same-origin for the
  // 自由排版 page to iframe without mixed-content or cross-origin trouble.
  app.get("/freeform/app", (c) => {
    try { return c.html(readFileSync(indexHtml, "utf8")); }
    catch { return c.notFound(); }
  });

  app.get("/api/fonts", (c) => c.json({ fonts: FONT_LIST }));

  // Built-in canvas presets (InkTag templates for 2.13" / 4.2" tags).
  app.get("/api/canvas/presets", (c) => c.json({ presets: PRESET_TEMPLATES }));

  app.get("/api/gateways", (c) => c.json(listGateways(db)));

  app.get("/api/gateways/:id", (c) => {
    const g = getGateway(db, c.req.param("id"));
    return g ? c.json(g) : c.notFound();
  });

  app.post("/api/gateways/:id/cmd", async (c) => {
    const gwId = c.req.param("id");
    const cmd = (await c.req.json()) as Record<string, unknown>;
    publishCommand(gwId, cmd);
    if (cmd.cmd === "set_hb" && typeof cmd.sec === "number") setHeartbeatSec(db, gwId, cmd.sec);
    return c.json({ status: "ok" });
  });

  app.post("/api/gateways/:id/image", async (c) => {
    const gwId = c.req.param("id");
    const dev = c.req.query("dev") ?? "";
    const form = await c.req.formData();
    const file = form.get("image");
    if (!(file instanceof File)) return c.text("need image file", 400);
    const buf = new Uint8Array(await file.arrayBuffer());
    const { w, h } = targetSize(db, gwId, dev);
    const data = processImage(buf, w, h);
    if (!data) return c.text("process image", 400);
    const ok = await publishImage(gwId, dev, data, "image");
    if (ok) markTagMode(db, gwId, dev, "image");
    return ok ? c.json({ status: "ok", bytes: data.length }) : c.text("publish fail", 500);
  });

  app.get("/api/gateways/:id/todo", (c) => {
    const g = getGateway(db, c.req.param("id"));
    return c.json({ items: g?.todoItems ?? [] });
  });

  app.post("/api/gateways/:id/todo", async (c) => {
    const gwId = c.req.param("id");
    const dev = c.req.query("dev") ?? "";
    const body = (await c.req.json()) as { items?: TodoItem[] };
    const items = body.items ?? [];
    setTodoItems(db, gwId, items);
    const { w, h } = targetSize(db, gwId, dev);
    const data = renderTodo(items, w, h);
    const ok = await publishImage(gwId, dev, data, "todo");
    if (ok) markTagMode(db, gwId, dev, "todo");
    return ok ? c.json({ status: "ok", bytes: data.length }) : c.text("publish fail", 500);
  });

  app.post("/api/gateways/:id/canvas", async (c) => {
    const gwId = c.req.param("id");
    const canvas = (await c.req.json()) as CanvasDef;
    const dev = c.req.query("dev") || canvas.dev || "";
    const { w, h } = targetSize(db, gwId, dev);
    canvas.width = w; canvas.height = h; // 强制按目标屏尺寸，保证字节数匹配屏缓冲
    // 保存画布到设备的 mode:freeform（供「自由排版」playlist 模式渲染）
    const tag = getGateway(db, gwId)?.devices.find((d) => d.mac === dev || d.name === dev);
    if (tag) {
      const devMac = tagMac(gwId, tag.mac);
      if (getDevice(db, devMac)) {
        asDevice(devMac, () => setSetting(db, "mode:freeform", JSON.stringify(canvas)));
      }
      setLastMode(db, devMac, "freeform");
    }
    const data = renderCanvas(canvas);
    const ok = await publishImage(gwId, dev, data, "canvas");
    return ok ? c.json({ status: "ok", bytes: data.length }) : c.text("publish fail", 500);
  });

  app.post("/api/gateways/:id/weather", async (c) => {
    const gwId = c.req.param("id");
    const dev = c.req.query("dev") ?? "";
    const lat = process.env.WEATHER_LAT ?? "30.6918";
    const lon = process.env.WEATHER_LON ?? "111.2860";
    const city = process.env.WEATHER_CITY ?? "";
    let temp = 0, code = 0;
    try { ({ temp, code } = await fetchWeather(lat, lon)); }
    catch (e) { return c.text(`fetch weather: ${e instanceof Error ? e.message : e}`, 500); }
    const { w, h } = targetSize(db, gwId, dev);
    const data = renderWeather(temp, code, w, h, city);
    const ok = await publishImage(gwId, dev, data, "weather");
    if (ok) markTagMode(db, gwId, dev, "weather");
    return ok ? c.json({ status: "ok", temp: `${temp}`, bytes: data.length }) : c.text("publish fail", 500);
  });

  app.post("/api/canvas/preview", async (c) => {
    const canvas = (await c.req.json()) as CanvasDef;
    const scale = Math.min(4, Math.max(1, Number(c.req.query("scale") ?? 1) | 0));
    const png = renderCanvasPng(canvas, scale, tagPanel(canvas.width, canvas.height));
    return c.body(png as Uint8Array<ArrayBuffer>, 200, { "Content-Type": "image/png", "Cache-Control": "no-store" });
  });

  app.post("/api/canvas/measure", async (c) => {
    const canvas = (await c.req.json()) as CanvasDef;
    return c.json({ boxes: measureItems(canvas) });
  });

  app.get("/api/weather/preview", async (c) => {
    const lat = c.req.query("lat") ?? process.env.WEATHER_LAT ?? "30.6918";
    const lon = c.req.query("lon") ?? process.env.WEATHER_LON ?? "111.2860";
    try {
      const { temp, code } = await fetchWeather(lat, lon);
      return c.json({ temp, code, desc: weatherDesc(code), lat, lon });
    } catch (e) {
      return c.text(e instanceof Error ? e.message : "weather fail", 502);
    }
  });
}
