// Gateway HTTP API, ported from the Go server (main.go): the gateway list, command /
// image / todo / canvas / weather endpoints, plus the canvas designer's own endpoints
// (fonts, canvas preview/measure, weather preview) and the designer page itself.
import type { Hono } from "hono";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import type { Db } from "../db.js";
import type { Panel } from "../panels.js";
import { listGateways, getGateway, setTodoItems, setHeartbeatSec } from "./db.js";
import { publishCommand, publishImage } from "./mqtt.js";
import { renderCanvas, renderCanvasPng, measureItems, weatherDesc } from "./canvas.js";
import { fetchWeather, renderWeather } from "./weather.js";
import { processImage } from "./image.js";
import { tagPanel } from "./panel.js";
import { type Canvas as CanvasDef, type TodoItem } from "./types.js";

const FONT_LIST = [
  { id: "zpix", name: "Z工坊像素黑体 CN", group: "墨水屏点阵" },
  { id: "muzai", name: "目哉像素", group: "墨水屏点阵" },
  { id: "wenquanyi", name: "文泉驿点阵宋体", group: "墨水屏点阵" },
  { id: "fusion", name: "缝合像素 · 简体中文", group: "墨水屏点阵" },
];

const indexHtml = fileURLToPath(new URL("../../assets/gateway/index.html", import.meta.url));

/** The standalone todo list, laid out as the Go server did (text + a filled 8×8 box). */
function renderTodo(items: TodoItem[], panel: Panel): Uint8Array {
  const c: CanvasDef = { background: 1, width: panel.width, height: panel.height, items: [] };
  let y = 4;
  for (const it of items) {
    if (y > panel.height - 20) break;
    c.items.push({ type: "text", text: it.text, x: 16, y, size: 16, color: 0, font: "fusion" });
    c.items.push({ type: "rect", x: 4, y: y + 4, w: 8, h: 8, color: it.done ? 2 : 0 });
    y += 18;
  }
  return renderCanvas(c, panel);
}

export function gatewayApiRoutes(app: Hono, db: Db): void {
  // The canvas designer (merged from gateway-server). Served same-origin so the /gateway
  // admin page can iframe it without mixed-content or cross-origin trouble.
  app.get("/gateway/app", (c) => {
    try { return c.html(readFileSync(indexHtml, "utf8")); }
    catch { return c.notFound(); }
  });

  app.get("/api/fonts", (c) => c.json({ fonts: FONT_LIST }));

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
    const form = await c.req.formData();
    const file = form.get("image");
    if (!(file instanceof File)) return c.text("need image file", 400);
    const buf = new Uint8Array(await file.arrayBuffer());
    const data = processImage(buf, 250, 122);
    if (!data) return c.text("process image", 400);
    const ok = await publishImage(gwId, data, "image");
    return ok ? c.json({ status: "ok", bytes: data.length }) : c.text("publish fail", 500);
  });

  app.get("/api/gateways/:id/todo", (c) => {
    const g = getGateway(db, c.req.param("id"));
    return c.json({ items: g?.todoItems ?? [] });
  });

  app.post("/api/gateways/:id/todo", async (c) => {
    const gwId = c.req.param("id");
    const body = (await c.req.json()) as { items?: TodoItem[] };
    const items = body.items ?? [];
    setTodoItems(db, gwId, items);
    const data = renderTodo(items, tagPanel(250, 122));
    const ok = await publishImage(gwId, data, "todo");
    return ok ? c.json({ status: "ok", bytes: data.length }) : c.text("publish fail", 500);
  });

  app.post("/api/gateways/:id/canvas", async (c) => {
    const gwId = c.req.param("id");
    const canvas = (await c.req.json()) as CanvasDef;
    const data = renderCanvas(canvas, tagPanel(canvas.width, canvas.height));
    const ok = await publishImage(gwId, data, "canvas");
    return ok ? c.json({ status: "ok", bytes: data.length }) : c.text("publish fail", 500);
  });

  app.post("/api/gateways/:id/weather", async (c) => {
    const gwId = c.req.param("id");
    const lat = process.env.WEATHER_LAT ?? "30.6918";
    const lon = process.env.WEATHER_LON ?? "111.2860";
    const city = process.env.WEATHER_CITY ?? "";
    let temp = 0, code = 0;
    try { ({ temp, code } = await fetchWeather(lat, lon)); }
    catch (e) { return c.text(`fetch weather: ${e instanceof Error ? e.message : e}`, 500); }
    const data = renderWeather(temp, code, tagPanel(250, 122), city);
    const ok = await publishImage(gwId, data, "weather");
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
