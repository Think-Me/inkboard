// Gateway HTTP API, ported from the Go server (main.go): the gateway list, command /
// image / todo / canvas / weather endpoints, plus the canvas designer's own endpoints
// (fonts, canvas preview/measure, weather preview) and the designer page itself.
import type { Hono } from "hono";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import type { Db } from "../db.js";
import { getOwnDevice, getSetting, setSetting, setRawSetting } from "../db.js";
import { asDevice } from "../data/content.js";
import { prepareCanvas, resolveCanvas, galleryWeather } from "./templateData.js";
import { listGateways, getGateway, setTodoItems, setHeartbeatSec, tagMac, setLastMode, upsertTagDevice, tagWithSize } from "./db.js";
import { sendTagImage } from "./wire.js";
import { publishCommand, publishCommandWithAck, publishImage } from "./mqtt.js";
import { renderCanvas, renderCanvasPng, measureItems, weatherDesc, renderTodo } from "./canvas.js";
import { fetchWeather, renderWeather } from "./weather.js";
import { processImage } from "./image.js";
import { SCREEN_SPECS, targetSize } from "./screen_specs.js";
import { PRESET_TEMPLATES } from "./presets.js";
import { type Canvas as CanvasDef, type TodoItem } from "./types.js";

const FONT_LIST = [
  { id: "wenquanyi", name: "文泉驿 9号", group: "墨水屏点阵" },
  { id: "fusion", name: "缝合像素 · 简体中文", group: "墨水屏点阵" },
];

const indexHtml = fileURLToPath(new URL("../../assets/gateway/index.html", import.meta.url));

/** Marks the mode last pushed to a tag (the overview echoes this instead of the playlist). */
function markTagMode(db: Db, gwId: string, dev: string, mode: string, frame: Uint8Array): void {
  const tag = getGateway(db, gwId)?.devices.find((d) => d.mac === dev || d.name === dev);
  if (tag && getOwnDevice(db, tagMac(gwId, tag.mac))) setLastMode(db, tagMac(gwId, tag.mac), mode, frame);
}

function validCanvas(c: CanvasDef): boolean {
  return Array.isArray(c?.items) && SCREEN_SPECS.some(s =>
    s.w === Math.max(c.width, c.height) && s.h === Math.min(c.width, c.height));
}

export function gatewayApiRoutes(app: Hono, db: Db, send = publishImage): void {
  // The canvas designer (merged from gateway-server), served same-origin for the
  // 自由排版 page to iframe without mixed-content or cross-origin trouble.
  app.get("/freeform/app", (c) => {
    try { return c.html(readFileSync(indexHtml, "utf8")); }
    catch { return c.notFound(); }
  });

  app.get("/api/fonts", (c) => c.json({ fonts: FONT_LIST }));

  // Built-in canvas presets (InkTag templates for 2.13" / 4.2" tags).
  app.get("/api/canvas/presets", (c) => c.json({ presets: PRESET_TEMPLATES }));

  const visible = (g: ReturnType<typeof listGateways>[number]) => ({
    ...g, devices: g.devices.filter(tag => getOwnDevice(db, tagMac(g.id, tag.mac))),
  });
  app.get("/api/gateways", (c) => c.json(listGateways(db).map(visible)));
  app.get("/api/canvas/presets/:id/preview", c => {
    const p = PRESET_TEMPLATES.find(p => p.id === c.req.param("id"));
    if (!p) return c.notFound();
    const png = renderCanvasPng(resolveCanvas(p.canvas, new Date(), galleryWeather));
    return c.body(png as Uint8Array<ArrayBuffer>, 200, { "Content-Type": "image/png", "Cache-Control": "private, max-age=60" });
  });

  app.get("/api/gateways/:id", (c) => {
    const g = getGateway(db, c.req.param("id"));
    return g ? c.json(visible(g)) : c.notFound();
  });

  app.post("/api/gateways/:id/cmd", async (c) => {
    const gwId = c.req.param("id");
    const cmd = (await c.req.json()) as Record<string, unknown>;
    if (cmd.cmd === "set_hb" && typeof cmd.sec === "number") {
      const res = await publishCommandWithAck(gwId, cmd, 3000);
      if (res === "ok") { setHeartbeatSec(db, gwId, cmd.sec); return c.json({ status: "ok" }); }
      if (res === "timeout") return c.text("网关未确认（可能固件较旧或已离线）", 504);
      return c.text("网关拒绝或 MQTT 未连接", 502);
    }
    if (!publishCommand(gwId, cmd)) return c.text("MQTT 未连接", 503);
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
    const ok = await sendTagImage(db, send, gwId, dev, data, "image");
    if (ok) markTagMode(db, gwId, dev, "photo", data);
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
    const ok = await sendTagImage(db, send, gwId, dev, data, "todo");
    if (ok) markTagMode(db, gwId, dev, "todo", data);
    return ok ? c.json({ status: "ok", bytes: data.length }) : c.text("publish fail", 500);
  });

  const target = (gwId: string, dev: string) => {
    const gw = getGateway(db, gwId);
    const tag = gw?.devices.find(t => t.mac === dev) ?? gw?.devices.find(t => t.name === dev);
    const d = tag && getOwnDevice(db, tagMac(gwId, tag.mac));
    return gw && tag && d ? { gw, tag, d } : undefined;
  };
  app.post("/api/gateways/:id/model", async c => {
    const { model } = await c.req.json<{ model: string }>();
    const t = target(c.req.param("id"), c.req.query("dev") ?? "");
    if (!t) return c.notFound();
    if (!["ZKC21B", "ZKC42B"].includes(model) || (t.tag.w && t.tag.h && !t.tag.manualSize))
      return c.text("仅未上报尺寸的旧网关可选择型号", 422);
    setRawSetting(db, "tag-size:" + t.d.mac, model);
    Object.assign(t.tag, tagWithSize(db, t.gw.id, t.tag));
    // A manual choice does not count as a new gateway heartbeat.
    db.prepare("UPDATE gateway SET devices = ? WHERE id = ?").run(JSON.stringify(t.gw.devices), t.gw.id);
    upsertTagDevice(db, t.gw.id, t.tag);
    db.prepare("UPDATE device SET last_seen = ? WHERE mac = ?").run(t.d.last_seen, t.d.mac);
    return c.json({ ok: true });
  });
  app.get("/api/gateways/:id/canvas", c => {
    const t = target(c.req.param("id"), c.req.query("dev") ?? "");
    if (!t) return c.notFound();
    const saved = asDevice(t.d.mac, () => getSetting(db, "mode:freeform", ""));
    return c.json({ canvas: saved ? JSON.parse(saved) : null });
  });
  app.post("/api/gateways/:id/canvas", async (c) => {
    const gwId = c.req.param("id");
    const canvas = await c.req.json<CanvasDef>();
    if (!validCanvas(canvas)) return c.text("不支持的画布尺寸", 422);
    const t = target(gwId, c.req.query("dev") || canvas.dev || "");
    if (!t) return c.text("请选择已连接的目标价签", 404);
    const { gw, tag, d } = t;
    if (!gw.online) return c.text("网关离线", 503);
    if (!tag.w || !tag.h) return c.text("网关未上报尺寸，请先选择屏幕型号", 422);
    const { w, h } = tag;
    if (Math.max(canvas.width, canvas.height) !== w || Math.min(canvas.width, canvas.height) !== h)
      return c.text("画布与目标屏尺寸不匹配，请重新选择模板或检查网关尺寸上报", 422);
    const resolved = await asDevice(d.mac, () => prepareCanvas(db, canvas, d));
    const data = renderCanvas(resolved);
    if (!await sendTagImage(db, send, gwId, tag.mac, data, "canvas")) return c.text("MQTT 未连接或发送中断", 503);
    asDevice(d.mac, () => setSetting(db, "mode:freeform", JSON.stringify(canvas)));
    setLastMode(db, d.mac, "freeform", data, canvas.height > canvas.width);
    return c.json({ status: "ok", bytes: data.length });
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
    const ok = await sendTagImage(db, send, gwId, dev, data, "weather");
    if (ok) markTagMode(db, gwId, dev, "weather", data);
    return ok ? c.json({ status: "ok", temp: `${temp}`, bytes: data.length }) : c.text("publish fail", 500);
  });

  app.post("/api/canvas/preview", async (c) => {
    const canvas = (await c.req.json()) as CanvasDef;
    const scale = Math.min(4, Math.max(1, Number(c.req.query("scale") ?? 1) | 0));
    if (!validCanvas(canvas)) return c.text("不支持的画布尺寸", 422);
    const t = target(c.req.query("gw") ?? "", c.req.query("dev") ?? "");
    const resolved = t ? await asDevice(t.d.mac, () => prepareCanvas(db, canvas, t.d)) : resolveCanvas(canvas, new Date());
    const png = renderCanvasPng(resolved, scale);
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
