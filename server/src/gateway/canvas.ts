// The gateway's canvas renderer, ported from the Go server (canvas.go): a JSON list of
// items drawn onto inkboard's pixel Canvas and packed 2bpp for the tag. Inks map 1:1 to
// inkboard's Ink (0=black 1=white 2=yellow 3=red), and the 2bpp packing is identical.
import { Canvas } from "../render/canvas.js";
import { Ink, type Panel } from "../panels.js";
import { resolveTones } from "../render/dither.js";
import { toNative } from "../render/orient.js";
import { pack2bpp, previewPng } from "../render/pack.js";
import { measure, glyphFor, lineHeight } from "../render/bdf.js";
import { faceForFont } from "./fonts.js";
import { tagPanel } from "./panel.js";
import { ditherImageToCanvas, decodeImageData } from "./image.js";
import { type Canvas as CanvasDef, type CanvasItem, type TodoItem } from "./types.js";
import QRCode from "qrcode";
import { describeCode } from "../data/weather.js";
import { drawWeatherIcon as drawForecastIcon } from "../render/weatherIcons.js";

const inkOf = (c?: number): Ink => ((c ?? 0) & 3) as Ink;

interface RichCell { ch: string; font: string; size: number; color: Ink }

/** Renders a canvas JSON onto an inkboard Canvas (for the freeform mode / previews). */
export function renderCanvasObj(c: CanvasDef, panel?: Panel): Canvas {
  const p = panel ?? tagPanel(c.width, c.height);
  const cv = new Canvas(p.width, p.height, inkOf(c.background));
  for (const item of c.items) drawItem(cv, item);
  resolveTones(cv, p);
  return cv;
}

/** Renders a canvas JSON to the packed 2bpp frame the tag expects. */
export function renderCanvas(c: CanvasDef, panel?: Panel): Uint8Array {
  const p = panel ?? tagPanel(c.width, c.height);
  const upright = panel && c.width === panel.width && c.height === panel.height ? panel : tagPanel(c.width, c.height);
  const cv = renderCanvasObj(c, upright);
  return pack2bpp(toNative(cv, c.height > c.width ? "portrait" : "landscape"), p);
}

/** PNG preview of a canvas (the editor's WYSIWYG). */
export function renderCanvasPng(c: CanvasDef, scale = 1, panel?: Panel): Uint8Array {
  const p = panel ?? tagPanel(c.width, c.height);
  return previewPng(renderCanvasObj(c, p), p, scale);
}

function drawItem(cv: Canvas, item: CanvasItem): void {
  switch (item.type) {
    case "text": drawText(cv, item); break;
    case "todo": drawTodoContainer(cv, item); break;
    case "rect": case "line": case "divider": drawRect(cv, item); break;
    case "table": drawTable(cv, item); break;
    case "list": drawList(cv, item); break;
    case "qrcode": drawQRCode(cv, item); break;
    case "image": drawImageItem(cv, item); break;
    case "device": drawDeviceItem(cv, item); break;
    case "weatherIcon":
      if (item.preview) drawForecastIcon(cv, describeCode(Number(item.preview)).icon, item.isDay ?? true,
        item.x, item.y, Math.min(item.w ?? 36, item.h ?? 36));
      break;
    case "weather": drawWeatherWidget(cv, item); break;
    case "imageslot": drawImageSlot(cv, item); break;
    case "stroke": drawStroke(cv, item); break;
  }
}

// ── text ──

function expandRich(item: CanvasItem): RichCell[] {
  const color = inkOf(item.color);
  const size = Math.min(300, item.size ?? 0);
  const font = item.font || "fusion";
  if (!item.runs || item.runs.length === 0) {
    return [...(item.text ?? "")].map((ch) => ({ ch, font, size, color }));
  }
  const out: RichCell[] = [];
  for (const run of item.runs) {
    const f = run.font || font;
    const s = (run.size ?? 0) >= 4 ? Math.min(300, run.size!) : size;
    const col = run.color !== undefined && run.color >= 0 && run.color < 4 ? (run.color as Ink) : color;
    for (const ch of run.text) out.push({ ch, font: f, size: s, color: col });
  }
  return out;
}

function richLineWidth(cells: RichCell[], fallback: number): number {
  let w = 0;
  for (const cell of cells) {
    const s = cell.size >= 4 ? cell.size : fallback;
    w += measure(faceForFont(cell.font, s), cell.ch);
  }
  return w;
}

function drawText(cv: Canvas, item: CanvasItem): void {
  let size = item.size ?? 0;
  if (size < 4) size = 16;
  if (size > 300) size = 300;
  const color = inkOf(item.color);
  const lineH = Math.max(1, Math.round(size * 1.1));
  const cells = expandRich(item);
  const lines: RichCell[][] = [[]];
  for (const cell of cells) {
    if (cell.ch === "\n") { lines.push([]); continue; }
    lines[lines.length - 1].push(cell);
  }
  for (let li = 0; li < lines.length; li++) {
    const cs = lines[li];
    const top = item.y + li * lineH;
    let w = richLineWidth(cs, size);
    // Fit live fields at whole bitmap multiples, then truncate within their own box.
    if (item.w && item.w > 0 && w > item.w) {
      while (w > item.w && cs.some(c => c.size > 12)) {
        for (const cell of cs) if (cell.size > 12) cell.size = Math.max(12, cell.size - 12);
        w = richLineWidth(cs, size);
      }
      // Small live weather fields can fit another character at native 10px.
      if (w > item.w && Math.max(cv.width, cv.height) === 250) {
        for (const cell of cs) if (cell.font === "fusion") cell.size = 10;
        w = richLineWidth(cs, size);
      }
      while (cs.length && w > item.w) {
        const last = cs.pop()!;
        w -= measure(faceForFont(last.font, last.size || size), last.ch);
      }
    }
    let x = item.x;
    if (item.w !== undefined && item.w > 0) {
      if (item.align === "center") x = item.x + Math.floor((item.w - w) / 2);
      else if (item.align === "right") x = item.x + item.w - w;
    }
    let penX = x;
    for (const cell of cs) {
      const f = faceForFont(cell.font, cell.size >= 4 ? cell.size : size);
      penX = cv.text(f, cell.ch, penX, top, cell.color);
    }
  }
}

// ── rect / line / divider ──

function drawRect(cv: Canvas, item: CanvasItem): void {
  const ink = inkOf(item.color);
  if (item.type === "line" || item.type === "divider") {
    const w = item.w ?? 40;
    cv.rect(item.x, item.y, item.x + w, item.y + 1, ink);
  } else {
    cv.rect(item.x, item.y, item.x + (item.w ?? 0), item.y + (item.h ?? 0), ink);
  }
}

// ── table ──

function drawTable(cv: Canvas, item: CanvasItem): void {
  const rows = item.cells ?? [];
  if (!rows.length) return;
  let cols = 0;
  for (const r of rows) if (r.length > cols) cols = r.length;
  if (!cols) return;
  const w = item.w && item.w > 0 ? item.w : 120;
  const h = item.h && item.h > 0 ? item.h : rows.length * 18;
  // Older saved timetables had no size. Keep their cells and use the
  // original small-screen face without changing calendar or 4.2" layouts.
  const compact = !item.calendar && Math.max(cv.width, cv.height) === 250;
  const font = faceForFont(item.font || "fusion", compact && item.size !== 12 ? 10 : 12);
  const box = compact ? lineHeight(font) : 12;
  for (let r = 0; r < rows.length; r++) {
    const y = item.y + Math.floor(r * h / rows.length);
    const y1 = item.y + Math.floor((r + 1) * h / rows.length);
    for (let c = 0; c < cols; c++) {
      const x = item.x + Math.floor(c * w / cols), x1 = item.x + Math.floor((c + 1) * w / cols);
      let t = rows[r][c] ?? "";
      const highlight = item.header && r === 0 || item.calendar && t === String(item.today);
      if (highlight) cv.rect(x, y, x1, y1, Ink.Red);
      if (!item.calendar) {
        cv.rect(x, y, x1, y + 1, inkOf(item.color));
        cv.rect(x, y, x + 1, y1, inkOf(item.color));
      }
      while (t && measure(font, t) > x1 - x - 2) t = t.slice(0,-1);
      cv.text(font, t, x + Math.floor((x1 - x - measure(font,t)) / 2), y + Math.floor((y1 - y - box) / 2),
        highlight ? Ink.White : item.calendar && (c === 0 || c === 6) ? Ink.Red : inkOf(item.color));
    }
  }
  if (!item.calendar) cv.frame(item.x, item.y, item.x + w, item.y + h, inkOf(item.color));
}

// ── list ──

function drawList(cv: Canvas, item: CanvasItem): void {
  const font = faceForFont(item.font ?? "fusion", 12);
  const col = inkOf(item.color);
  const lineH = 16;
  const items = item.items ?? [];
  for (let i = 0; i < items.length; i++) {
    const y = item.y + i * lineH;
    const done = i < (item.checks ?? []).length && item.checks![i];
    drawCheckBox(cv, item.x, y + 3, 8, col, done);
    let penX = item.x + 12;
    const top = y;
    for (const ch of items[i]) {
      if (item.w !== undefined && item.w > 0 && penX > item.x + item.w - 2) break;
      penX = cv.text(font, ch, penX, top, col);
    }
  }
}

function drawCheckBox(cv: Canvas, x: number, y: number, size: number, col: Ink, done: boolean): void {
  cv.rect(x, y, x + size, y + 1, col);
  cv.rect(x, y + size - 1, x + size, y + size, col);
  cv.rect(x, y, x + 1, y + size, col);
  cv.rect(x + size - 1, y, x + size, y + size, col);
  if (done) {
    cv.rect(x + 2, y + Math.floor(size / 2) - 1, x + 4, y + Math.floor(size / 2), col);
    cv.rect(x + 4, y + Math.floor(size / 2), x + 6, y + Math.floor(size / 2) + 1, col);
  }
}

// ── qrcode ──

function drawQRCode(cv: Canvas, item: CanvasItem): void {
  let txt = item.data ?? "";
  if (!txt) txt = item.text ?? "";
  if (!txt) txt = "InkTag";
  let qr: ReturnType<typeof QRCode.create>;
  try { qr = QRCode.create(txt, { errorCorrectionLevel: "M" }); } catch { return; }
  const n = qr.modules.size;
  if (!n) return;
  const size = item.w ?? 48;
  const cell = Math.floor(size / (n + 8));
  if (!cell) return;
  cv.rect(item.x, item.y, item.x + size, item.y + size, Ink.White);
  const pad = Math.floor((size - cell * n) / 2);
  for (let r = 0; r < n; r++) {
    for (let c = 0; c < n; c++) {
      cv.rect(item.x + pad + c * cell, item.y + pad + r * cell, item.x + pad + (c + 1) * cell, item.y + pad + (r + 1) * cell,
        qr.modules.get(r, c) ? Ink.Black : Ink.White);
    }
  }
}

// ── stroke ──

function drawStroke(cv: Canvas, item: CanvasItem): void {
  const col = inkOf(item.color);
  const th = item.thickness && item.thickness >= 1 ? item.thickness : 2;
  const pts = item.points ?? [];
  if (!pts.length) return;
  const dot = (px: number, py: number) => cv.rect(item.x + px - Math.floor(th / 2), item.y + py - Math.floor(th / 2), item.x + px - Math.floor(th / 2) + th, item.y + py - Math.floor(th / 2) + th, col);
  dot(pts[0][0], pts[0][1]);
  for (let i = 1; i < pts.length; i++) {
    const [x0, y0] = pts[i - 1], [x1, y1] = pts[i];
    const steps = Math.max(Math.abs(x1 - x0), Math.abs(y1 - y0), 1);
    for (let s = 0; s <= steps; s++) dot(x0 + Math.floor((x1 - x0) * s / steps), y0 + Math.floor((y1 - y0) * s / steps));
  }
}

// ── image ──

function drawImageItem(cv: Canvas, item: CanvasItem): void {
  const w = Math.round(item.w ?? 0), h = Math.round(item.h ?? 0);
  if (w <= 0 || h <= 0 || w > 1600 || h > 1600) return;
  const tile = new Canvas(w, h, inkOf(item.color ?? 1));
  const src = item.data ? decodeImageData(item.data) : undefined;
  if (src) {
    ditherImageToCanvas(tile, src, 0, 0, w, h, item.dither ?? "", inkOf(item.color ?? 1), item.fit);
  } else {
    // A visible, selectable photo slot even before a file has been chosen.
    tile.frame(0, 0, w, h, Ink.Black);
    const cx = Math.floor(w * (item.shape === "diagonal-left" ? .25 : item.shape === "diagonal-right" ? .75 : .5));
    tile.text(faceForFont("fusion", 12), "添加照片", cx - 24, Math.floor(h / 2) - 6, Ink.Black);
  }
  const r = Math.min(16, w / 4, h / 4);
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
    const u = (x + .5) / w, v = (y + .5) / h;
    if (item.shape === "ellipse" && (2*u-1)**2 + (2*v-1)**2 > 1) continue;
    if (item.shape === "rounded" && Math.max(0, r - Math.min(x,w-1-x))**2 + Math.max(0, r - Math.min(y,h-1-y))**2 > r*r) continue;
    if (item.shape === "diagonal-left" && u + v >= 1 || item.shape === "diagonal-right" && u + v < 1) continue;
    const edge = !src && (item.shape === "rounded" &&
      Math.max(0, r - Math.min(x,w-1-x))**2 + Math.max(0, r - Math.min(y,h-1-y))**2 > (r-1.2)**2 ||
      item.shape === "ellipse" && (2*u-1)**2 + (2*v-1)**2 > .96 ||
      item.shape?.startsWith("diagonal") && Math.abs(u+v-1) < .005);
    cv.set(item.x + x, item.y + y, edge ? Ink.Black : tile.get(x, y));
  }
}

// ── device (clock / calendar / battery) ──

function drawDeviceItem(cv: Canvas, item: CanvasItem): void {
  const col = inkOf(item.color);
  switch (item.device) {
    case "clock": {
      let t = item.preview || "10:08";
      if (item.twelve_hour) {
        const [hh, mm] = t.split(":");
        let h = parseInt(hh, 10) || 0;
        const ap = h >= 12 ? "PM" : "AM";
        if (h > 12) h -= 12;
        if (h === 0) h = 12;
        t = `${String(h).padStart(2, "0")}:${mm} ${ap}`;
      }
      const sz = Math.max(item.size ?? 0, 16);
      const f = faceForFont(item.font ?? "fusion", sz);
      const w = measure(f, t);
      const ox = item.w && item.w > w ? item.x + Math.floor((item.w - w) / 2) : item.x;
      cv.text(f, t, ox, item.y, col);
      break;
    }
    case "calendar": {
      const parts = (item.preview ?? "").split("|");
      let date = "12月14日", week = "周一", lunar = "冬月初二";
      if (parts.length >= 2) { date = parts[0]; week = parts[1]; }
      if (parts.length >= 3 && parts[2]) lunar = parts[2];
      const w = item.w && item.w > 0 ? item.w : 80;
      const h = item.h && item.h > 0 ? item.h : 24;
      if (item.banded_weekdays) {
        cv.rect(item.x, item.y, item.x + w, item.y + 10, Ink.Black);
        cv.text(faceForFont(item.font ?? "fusion", 10), week, item.x + 2, item.y, Ink.White);
      } else {
        cv.text(faceForFont(item.font ?? "fusion", 10), week, item.x + 2, item.y, col);
      }
      cv.text(faceForFont(item.font ?? "fusion", 10), date, item.x + 2, item.y + 11, col);
      if (item.show_lunar) cv.text(faceForFont(item.font ?? "fusion", 8), lunar, item.x + 2, item.y + h - 10, col);
      if (item.grid_lines) {
        cv.rect(item.x, item.y + 10, item.x + w, item.y + 11, col);
        cv.rect(item.x, item.y + h - 1, item.x + w, item.y + h, col);
      }
      break;
    }
    case "battery": {
      const w = item.w && item.w > 0 ? item.w : 24;
      const h = item.h && item.h > 0 ? item.h : 10;
      cv.frame(item.x, item.y, item.x + w - 2, item.y + h, col);
      cv.rect(item.x + w - 2, item.y + 3, item.x + w, item.y + h - 3, col);
      let lvl = parseInt(item.preview ?? "3", 10);
      if (lvl > 4) lvl = 4;
      if (lvl < 0) lvl = 0;
      for (let i = 0; i < lvl; i++) {
        cv.rect(item.x + 2 + i * Math.floor((w - 6) / 4), item.y + 2, item.x + 2 + i * Math.floor((w - 6) / 4) + Math.max(1, Math.floor((w - 6) / 4) - 1), item.y + h - 2, col);
      }
      break;
    }
  }
}

// ── weather widget ──

function drawWeatherWidget(cv: Canvas, item: CanvasItem): void {
  const col = inkOf(item.color);
  const parts = (item.preview ?? "").split("|");
  let temp = "25.5", code = 0, city = "杭州";
  if (parts.length >= 2) {
    temp = parts[0];
    code = parseInt(parts[1], 10) || 0;
    if (parts.length >= 3 && parts[2]) city = parts[2];
  }
  if (item.data) city = item.data;
  const size = Math.max(item.size ?? 0, 16);
  const font = faceForFont(item.font ?? "fusion", size);
  cv.text(font, city, item.x, item.y, col);
  cv.text(faceForFont(item.font ?? "fusion", size * 2), temp + "°", item.x, item.y + Math.round(size * 1.4), col);
  const iconX = item.x + Math.max((item.w ?? 0) - 24, 60);
  drawWeatherIcon(cv, iconX, item.y + 4, code, col);
  cv.text(font, weatherDesc(code), iconX - 8, item.y + Math.round(size * 2.2), col);
}

export function weatherDesc(code: number): string {
  if (code === 0) return "Clear";
  if (code <= 3) return "Cloudy";
  if (code <= 48) return "Fog";
  if (code <= 67) return "Rain";
  if (code <= 77) return "Snow";
  if (code <= 82) return "Shower";
  return "Storm";
}

function drawWeatherIcon(cv: Canvas, x: number, y: number, code: number, c: Ink): void {
  if (code === 0) {
    for (let a = 0; a < 8; a++) {
      const rad = a * Math.PI / 4;
      cv.rect(x + 8 + Math.round(6 * Math.cos(rad)), y + 8 + Math.round(6 * Math.sin(rad)), x + 8 + Math.round(6 * Math.cos(rad)) + 1, y + 8 + Math.round(6 * Math.sin(rad)) + 1, c);
    }
    cv.rect(x + 6, y + 6, x + 11, y + 11, c);
  } else if (code <= 3) {
    cv.rect(x + 2, y + 10, x + 16, y + 12, c);
    cv.rect(x + 5, y + 7, x + 13, y + 10, c);
    cv.rect(x + 9, y + 5, x + 14, y + 7, c);
  } else if (code <= 48) {
    for (let i = 0; i < 3; i++) cv.rect(x + 2, y + 5 + i * 4, x + 16, y + 6 + i * 4, c);
  } else if (code <= 82) {
    cv.rect(x + 2, y + 4, x + 16, y + 6, c);
    cv.rect(x + 5, y + 2, x + 13, y + 4, c);
    for (let i = 0; i < 4; i++) cv.rect(x + 3 + i * 4, y + 9, x + 4 + i * 4, y + 12, c);
  } else if (code <= 77) {
    cv.rect(x + 2, y + 4, x + 16, y + 6, c);
    for (let i = 0; i < 4; i++) {
      cv.rect(x + 3 + i * 4, y + 9, x + 5 + i * 4, y + 10, c);
      cv.rect(x + 4 + i * 4, y + 8, x + 5 + i * 4, y + 11, c);
    }
  } else {
    cv.rect(x + 2, y + 3, x + 16, y + 5, c);
    cv.rect(x + 8, y + 6, x + 10, y + 9, c);
    cv.rect(x + 5, y + 9, x + 9, y + 11, c);
    cv.rect(x + 4, y + 11, x + 6, y + 13, c);
  }
}

// ── image slot ──

function drawImageSlot(cv: Canvas, item: CanvasItem): void {
  const col = inkOf(item.color);
  const w = item.w && item.w > 0 ? item.w : 60;
  const h = item.h && item.h > 0 ? item.h : 40;
  for (let x = 0; x < w; x += 4) {
    cv.rect(item.x + x, item.y, item.x + x + 2, item.y + 1, col);
    cv.rect(item.x + x, item.y + h - 1, item.x + x + 2, item.y + h, col);
  }
  for (let y = 0; y < h; y += 4) {
    cv.rect(item.x, item.y + y, item.x + 1, item.y + y + 2, col);
    cv.rect(item.x + w - 1, item.y + y, item.x + w, item.y + y + 2, col);
  }
  const slots = (item.preview ?? "").replace(/\s/g, "") || "1,2,3";
  const font = faceForFont(item.font ?? "fusion", 12);
  cv.text(font, "槽 " + slots, item.x + 3, item.y + 2, col);
  if ((item.slot_secs ?? 0) > 0) cv.text(font, `${item.slot_secs}s`, item.x + 3, item.y + 16, col);
  if (h >= 52) cv.text(font, "图槽轮播", item.x + 3, item.y + h - 14, col);
}

// ── todo container ──

function drawTodoContainer(cv: Canvas, item: CanvasItem): void {
  let rows = item.cells ?? [];
  if (!rows.length) {
    if (item.text) rows = [item.text.split("\n")];
    if (!rows.length) return;
  }
  const texts = rows.map((r) => r[0] ?? "");
  let size = item.size ?? 0;
  if (size < 4) size = 12;
  if (size > 300) size = 300;
  const font = faceForFont(item.font ?? "fusion", size);
  const box = Math.max(6, Math.round(size * 0.7));
  const gap = Math.round(size * 0.3) + 2;
  const lineH = item.h && item.h > 0 ? Math.floor(item.h / texts.length) : Math.round(size * 1.6);
  const checkColor = Ink.Red;
  const textColor = inkOf(item.color) === Ink.Red ? Ink.Black : inkOf(item.color);
  for (let i = 0; i < texts.length; i++) {
    const y = item.y + i * lineH;
    const by = y + Math.floor((lineH - box) / 2);
    drawCheckBox(cv, item.x, by, box, checkColor, i < (item.checks ?? []).length && item.checks![i]);
    const top = by + Math.floor((box - font.ascent) / 2);
    drawText(cv, { type: "text", text: texts[i], x: item.x + box + gap, y: top, font: item.font,
      size, color: textColor, w: item.w ? Math.max(1, item.w - box - gap) : undefined });
  }
}

// ── measurement (the editor's selection boxes) ──

export interface ItemBox { x: number; y: number; w: number; h: number }

export function measureItems(c: CanvasDef): ItemBox[] {
  return c.items.map((item) => {
    switch (item.type) {
      case "text": case "todo": {
        let size = item.size ?? 0;
        if (size < 4) size = 12;
        if (size > 300) size = 300;
        const lines = item.type === "todo" && (item.cells?.length ?? 0) > 0
          ? item.cells!.map((r) => r[0] ?? "")
          : (item.text ?? "").split("\n");
        const indent = item.type === "todo" ? Math.round(size * 0.6) + Math.round(size * 0.25) + 2 : 0;
        let maxW = 0;
        for (const line of lines) {
          const lw = measure(faceForFont(item.font ?? "fusion", size), line) + indent;
          if (lw > maxW) maxW = lw;
        }
        const lh = item.type === "todo" ? Math.round(size * 1.6) : Math.round(size * 1.1);
        return { x: item.x, y: item.y, w: item.w || maxW + 4, h: item.h || lines.length * lh + 4 };
      }
      case "line": case "divider":
        return { x: item.x, y: item.y, w: item.w && item.w > 0 ? item.w : 40, h: 2 };
      case "table": {
        const rows = item.cells ?? [];
        let cols = 0;
        for (const r of rows) if (r.length > cols) cols = r.length;
        return { x: item.x, y: item.y, w: item.w && item.w > 0 ? item.w : cols * 40, h: item.h && item.h > 0 ? item.h : rows.length * 18 };
      }
      case "list":
        return { x: item.x, y: item.y, w: item.w && item.w > 0 ? item.w : 100, h: Math.max(16, (item.items ?? []).length * 16) };
      case "qrcode": {
        const sz = item.w && item.w > 0 ? item.w : 48;
        return { x: item.x, y: item.y, w: sz, h: sz };
      }
      case "weather":
        return { x: item.x, y: item.y, w: item.w && item.w > 0 ? item.w : 120, h: item.h && item.h > 0 ? item.h : 52 };
      case "imageslot":
        return { x: item.x, y: item.y, w: item.w && item.w > 0 ? item.w : 70, h: item.h && item.h > 0 ? item.h : 44 };
      case "stroke": {
        if (item.trend) return { x: item.x, y: item.y, w: item.w!, h: item.h! };
        const pts = item.points ?? [];
        let minX = 1 << 30, minY = 1 << 30, maxX = 0, maxY = 0;
        for (const p of pts) {
          if (p[0] < minX) minX = p[0];
          if (p[1] < minY) minY = p[1];
          if (p[0] > maxX) maxX = p[0];
          if (p[1] > maxY) maxY = p[1];
        }
        if (!pts.length) { minX = 0; minY = 0; maxX = 20; maxY = 20; }
        return { x: item.x + minX, y: item.y + minY, w: maxX - minX + 4, h: maxY - minY + 4 };
      }
      default:
        return { x: item.x, y: item.y, w: item.w ?? 0, h: item.h ?? 0 };
    }
  });
}

// ── standalone todo list (server-side API), ported from canvas.go ──

export function renderTodo(items: TodoItem[], w: number, h: number): Uint8Array {
  if (w <= 0) w = 250;
  if (h <= 0) h = 122;
  const c: CanvasDef = { background: 1, width: w, height: h, items: [] };
  let y = 4;
  for (const it of items) {
    if (y > h - 20) break;
    c.items.push({ type: "text", text: it.text, x: 16, y, size: 16, color: 0, font: "fusion" });
    c.items.push({ type: "rect", x: 4, y: y + 4, w: 8, h: 8, color: it.done ? 2 : 0 });
    y += 18;
  }
  return renderCanvas(c, tagPanel(w, h));
}

// re-export for the todo / weather renderers
export { glyphFor, measure };
